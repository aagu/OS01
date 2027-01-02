// kernel/fs/flock.c — POSIX advisory byte-range record locking (fcntl F_GETLK/F_SETLK/F_SETLKW)
//
// Design:
//   - Locks are keyed by underlying inode identity (node->mount, vfs_node_stable_ino(node))
//     so separate open() calls on the same file share the same lock domain.
//   - Ownership is per-process (files_t *owner); all threads in a thread group
//     share one files_t*, while fork() gives the child a distinct files_t*.
//   - Per POSIX, closing any descriptor to an inode releases all locks held by
//     that process on that inode (flock_release_file()).
//   - Lock order: g_flock_lock is NEVER nested with g_flock_wq.lock, and
//     kmalloc/kfree/schedule() are NEVER called while holding g_flock_lock.

#include <fs/flock.h>
#include <arch/irq.h>
#include <fs/file.h>
#include <fs/vfs.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <sync/wait.h>
#include <arch/spinlock.h>
#include <memory/slab.h>
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <limits.h>

#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

typedef struct flock_entry {
    struct flock_entry *next;
    const void         *mount;
    uint64_t            ino;
    files_t            *owner;
    pid_t               pid;
    short               type;   // F_RDLCK or F_WRLCK
    uint64_t            start;
    uint64_t            end;    // inclusive; UINT64_MAX means "to EOF"
} flock_entry_t;

static spinlock_T     g_flock_lock = SPINLOCK_INIT;
static flock_entry_t *g_flock_head = NULL;
static uint32_t       g_flock_count = 0;
static wait_queue_t   g_flock_wq;
static volatile int   g_flock_wq_inited = 0;

static void flock_ensure_wq(void)
{
    if (__sync_bool_compare_and_swap(&g_flock_wq_inited, 0, 1)) {
        wait_queue_init(&g_flock_wq);
        __sync_synchronize();
        g_flock_wq_inited = 2;
    } else {
        while (g_flock_wq_inited != 2) {
            __sync_synchronize();
        }
    }
}

static inline bool flock_same_inode(const flock_entry_t *e,
                                    const void *mount, uint64_t ino)
{
    return e->mount == mount && e->ino == ino;
}

static inline bool flock_ranges_overlap(uint64_t s1, uint64_t e1,
                                        uint64_t s2, uint64_t e2)
{
    return s1 <= e2 && s2 <= e1;
}

static inline bool flock_conflicts(const flock_entry_t *existing,
                                   const void *mount, uint64_t ino,
                                   const files_t *owner, short req_type,
                                   uint64_t start, uint64_t end)
{
    if (!flock_same_inode(existing, mount, ino))
        return false;
    if (existing->owner == owner)
        return false;
    if (!flock_ranges_overlap(existing->start, existing->end, start, end))
        return false;
    return (existing->type == F_WRLCK || req_type == F_WRLCK);
}

static int flock_compute_range(file_t *f, const struct flock *fl,
                               uint64_t *out_start, uint64_t *out_end)
{
    int64_t base;
    switch (fl->l_whence) {
    case SEEK_SET:
        base = 0;
        break;
    case SEEK_CUR:
        base = (int64_t)f->offset;
        break;
    case SEEK_END:
        base = (int64_t)vfs_node_live_size(f->node);
        break;
    default:
        return -EINVAL;
    }

    int64_t start;
    if (__builtin_add_overflow(base, (int64_t)fl->l_start, &start))
        return -EOVERFLOW;

    int64_t len = (int64_t)fl->l_len;
    if (len == 0) {
        if (start < 0)
            return -EINVAL;
        *out_start = (uint64_t)start;
        *out_end   = UINT64_MAX;
        return 0;
    }

    if (len > 0) {
        if (start < 0)
            return -EINVAL;
        int64_t end;
        if (__builtin_add_overflow(start, len - 1, &end))
            return -EOVERFLOW;
        *out_start = (uint64_t)start;
        *out_end   = (uint64_t)end;
        return 0;
    }

    // len < 0: range is [start + len, start - 1]
    int64_t real_start;
    if (__builtin_add_overflow(start, len, &real_start))
        return -EINVAL;
    if (real_start < 0 || start <= 0)
        return -EINVAL;
    *out_start = (uint64_t)real_start;
    *out_end   = (uint64_t)(start - 1);
    return 0;
}

static void flock_free_list(flock_entry_t *head)
{
    while (head) {
        flock_entry_t *next = head->next;
        kfree(head);
        head = next;
    }
}

// Coalesce adjacent or overlapping locks of the same (mount, ino, owner, type).
// Caller holds g_flock_lock. Freed nodes are appended to *to_free.
static void flock_coalesce_locked(const void *mount, uint64_t ino,
                                  files_t *owner, short type,
                                  flock_entry_t **to_free)
{
    bool merged;
    do {
        merged = false;
        for (flock_entry_t *a = g_flock_head; a && !merged; a = a->next) {
            if (!flock_same_inode(a, mount, ino) || a->owner != owner || a->type != type)
                continue;
            flock_entry_t **pp = &a->next;
            while (*pp) {
                flock_entry_t *b = *pp;
                if (flock_same_inode(b, mount, ino) && b->owner == owner && b->type == type) {
                    bool adj_or_overlap =
                        (a->start <= b->end && b->start <= a->end) ||
                        (a->end != UINT64_MAX && a->end + 1 == b->start) ||
                        (b->end != UINT64_MAX && b->end + 1 == a->start);
                    if (adj_or_overlap) {
                        if (b->start < a->start) a->start = b->start;
                        if (b->end > a->end) a->end = b->end;
                        *pp = b->next;
                        g_flock_count--;
                        b->next = *to_free;
                        *to_free = b;
                        merged = true;
                        break;
                    }
                }
                pp = &b->next;
            }
        }
    } while (merged);
}

// Apply unlock or new lock for `owner` on [start, end].
// Caller holds g_flock_lock and supplies up to 2 pre-allocated spare nodes.
// Sets *need_wake = true if any lock was removed or downgraded from F_WRLCK.
static void flock_apply_locked(const void *mount, uint64_t ino,
                               files_t *owner, pid_t owner_pid,
                               short type, uint64_t start, uint64_t end,
                               flock_entry_t **spare_split,
                               flock_entry_t **spare_new,
                               flock_entry_t **to_free,
                               bool *need_wake)
{
    // First remove/trim/split all existing locks of `owner` overlapping [start, end].
    flock_entry_t **pp = &g_flock_head;
    while (*pp) {
        flock_entry_t *cur = *pp;
        if (!flock_same_inode(cur, mount, ino) || cur->owner != owner ||
            !flock_ranges_overlap(cur->start, cur->end, start, end)) {
            pp = &cur->next;
            continue;
        }

        if (type == F_UNLCK || (cur->type == F_WRLCK && type == F_RDLCK))
            *need_wake = true;

        if (start <= cur->start && end >= cur->end) {
            // Completely covered: remove cur.
            *pp = cur->next;
            g_flock_count--;
            cur->next = *to_free;
            *to_free = cur;
        } else if (start > cur->start && end < cur->end) {
            // Strictly inside cur: split into [cur->start, start-1] and [end+1, cur->end].
            flock_entry_t *right = *spare_split;
            *spare_split = NULL;
            right->mount = cur->mount;
            right->ino   = cur->ino;
            right->owner = cur->owner;
            right->pid   = cur->pid;
            right->type  = cur->type;
            right->start = end + 1;
            right->end   = cur->end;
            right->next  = cur->next;
            cur->end     = start - 1;
            cur->next    = right;
            g_flock_count++;
            pp = &right->next;
        } else if (start <= cur->start) {
            // Left overlap: keep [end+1, cur->end].
            cur->start = end + 1;
            pp = &cur->next;
        } else {
            // Right overlap: keep [cur->start, start-1].
            cur->end = start - 1;
            pp = &cur->next;
        }
    }

    if (type != F_UNLCK) {
        flock_entry_t *n = *spare_new;
        *spare_new = NULL;
        n->mount = mount;
        n->ino   = ino;
        n->owner = owner;
        n->pid   = owner_pid;
        n->type  = type;
        n->start = start;
        n->end   = end;
        n->next  = g_flock_head;
        g_flock_head = n;
        g_flock_count++;
        flock_coalesce_locked(mount, ino, owner, type, to_free);
    }
}

int flock_fcntl(file_t *f, files_t *owner, pid_t owner_pid,
                int cmd, struct flock *kfl)
{
    if (!f || !owner || !kfl)
        return -EINVAL;
    if (f->type != FD_VFS || !f->node)
        return -EINVAL;

    short ltype = kfl->l_type;
    if (ltype != F_RDLCK && ltype != F_WRLCK && ltype != F_UNLCK)
        return -EINVAL;

    if (cmd == F_SETLK || cmd == F_SETLKW) {
        int acc = f->flags & 3;
        if (ltype == F_RDLCK && acc != O_RDONLY && acc != O_RDWR)
            return -EBADF;
        if (ltype == F_WRLCK && acc != O_WRONLY && acc != O_RDWR)
            return -EBADF;
    }

    uint64_t start = 0, end = 0;
    int rrc = flock_compute_range(f, kfl, &start, &end);
    if (rrc < 0)
        return rrc;

    const void *mount = f->node->mount;
    uint64_t ino = vfs_node_stable_ino(f->node);

    flock_ensure_wq();

    if (cmd == F_GETLK) {
        if (ltype == F_UNLCK)
            return -EINVAL;

        uint64_t fl = spin_lock_irqsave(&g_flock_lock);
        flock_entry_t *conflict = NULL;
        for (flock_entry_t *e = g_flock_head; e; e = e->next) {
            if (flock_conflicts(e, mount, ino, owner, ltype, start, end)) {
                conflict = e;
                break;
            }
        }
        if (conflict) {
            kfl->l_type   = conflict->type;
            kfl->l_whence = SEEK_SET;
            kfl->l_start  = (off_t)conflict->start;
            kfl->l_len    = (conflict->end == UINT64_MAX)
                          ? 0
                          : (off_t)(conflict->end - conflict->start + 1);
            kfl->l_pid    = conflict->pid;
        } else {
            kfl->l_type = F_UNLCK;
        }
        spin_unlock_irqrestore(&g_flock_lock, fl);
        return 0;
    }

    if (cmd != F_SETLK && cmd != F_SETLKW)
        return -EINVAL;

    // Pre-allocate up to 2 spare entries outside g_flock_lock.
    flock_entry_t *spare_split = (flock_entry_t *)kmalloc(sizeof(flock_entry_t));
    if (!spare_split)
        return -ENOLCK;
    flock_entry_t *spare_new = NULL;
    if (ltype != F_UNLCK) {
        spare_new = (flock_entry_t *)kmalloc(sizeof(flock_entry_t));
        if (!spare_new) {
            kfree(spare_split);
            return -ENOLCK;
        }
    }

    int ret = 0;
    bool need_wake = false;
    flock_entry_t *to_free = NULL;

    for (;;) {
        if (cmd == F_SETLKW && ltype != F_UNLCK)
            wait_queue_arm(&g_flock_wq);

        uint64_t fl = spin_lock_irqsave(&g_flock_lock);
        bool blocked = false;
        if (ltype != F_UNLCK) {
            for (flock_entry_t *e = g_flock_head; e; e = e->next) {
                if (flock_conflicts(e, mount, ino, owner, ltype, start, end)) {
                    blocked = true;
                    break;
                }
            }
        }

        if (!blocked) {
            flock_apply_locked(mount, ino, owner, owner_pid, ltype, start, end,
                               &spare_split, &spare_new, &to_free, &need_wake);
            spin_unlock_irqrestore(&g_flock_lock, fl);
            if (cmd == F_SETLKW && ltype != F_UNLCK)
                wait_queue_disarm_wq(&g_flock_wq);
            ret = 0;
            break;
        }

        spin_unlock_irqrestore(&g_flock_lock, fl);

        if (cmd == F_SETLK) {
            ret = -EAGAIN;
            break;
        }

        if (signal_wait_should_abort(current)) {
            wait_queue_disarm_wq(&g_flock_wq);
            ret = -EINTR;
            break;
        }

        schedule();
        arch_local_irq_enable();
        wait_queue_disarm_wq(&g_flock_wq);

        if (signal_wait_should_abort(current)) {
            ret = -EINTR;
            break;
        }
    }

    if (spare_split) kfree(spare_split);
    if (spare_new)   kfree(spare_new);
    flock_free_list(to_free);

    if (need_wake)
        wait_queue_wake_all(&g_flock_wq);

    return ret;
}

void flock_release_file(files_t *owner, file_t *f)
{
    if (!owner || !f || f->type != FD_VFS || !f->node)
        return;

    // Fast path: no locks active anywhere in the system.
    if (__atomic_load_n(&g_flock_count, __ATOMIC_RELAXED) == 0)
        return;

    const void *mount = f->node->mount;
    uint64_t ino = vfs_node_stable_ino(f->node);
    flock_entry_t *to_free = NULL;

    uint64_t fl = spin_lock_irqsave(&g_flock_lock);
    flock_entry_t **pp = &g_flock_head;
    while (*pp) {
        flock_entry_t *cur = *pp;
        if (cur->owner == owner && flock_same_inode(cur, mount, ino)) {
            *pp = cur->next;
            g_flock_count--;
            cur->next = to_free;
            to_free = cur;
        } else {
            pp = &cur->next;
        }
    }
    spin_unlock_irqrestore(&g_flock_lock, fl);

    if (to_free) {
        flock_free_list(to_free);
        if (g_flock_wq_inited == 2)
            wait_queue_wake_all(&g_flock_wq);
    }
}

#ifdef OS01_HOST_TEST
void flock_test_reset(void)
{
    flock_entry_t *to_free = NULL;
    uint64_t fl = spin_lock_irqsave(&g_flock_lock);
    to_free = g_flock_head;
    g_flock_head = NULL;
    g_flock_count = 0;
    spin_unlock_irqrestore(&g_flock_lock, fl);
    flock_free_list(to_free);
}
#endif
