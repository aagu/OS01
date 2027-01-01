#include <fs/file.h>
#include <driver/wm_control.h>

__attribute__((weak)) bool wm_ctl_is_file(const struct file *f)
{
    (void)f;
    return false;
}
#include <fs/flock.h>
#ifdef OS01_HOST_TEST
__attribute__((weak)) void flock_release_file(files_t *owner, file_t *f)
{
    (void)owner;
    (void)f;
}
#endif

__attribute__((weak)) void kqueue_notify_fd_close(files_t *fs, int fd,
                                                  file_t *closed_file)
{
    (void)fs;
    (void)fd;
    (void)closed_file;
}
#include <fs/tmpfs.h>
#include <fs/vfs.h>
#include <core/debug.h>
#include <sched/task.h>
#include <sched/signal.h>
#include <sched/resource.h>
#include <arch/irq.h>
#include <memory/slab.h>
#include <kernel.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fs/poll.h>
#include <tty/pty.h>
#include <fs/devfs.h>
#include <sys/stat.h>
#include <memory/uaccess.h>
#include <memory/shared_backing.h>
#include <selftest/boot_failure_fixture.h>
#include <arch/features.h>
#include <arch/mmu.h>            // ARCH_PAGE_OFFSET (kernel VA lower bound)   // OS01_HAS_NET (lwIP socket fd paths)

// ── Forward declarations ─────────────────────────────────────
void pipe_wake_readers(pipe_t *p);
void pipe_wake_writers(pipe_t *p);

// ── PTY allocation lock ─────────────────────────────────────
spinlock_T pty_lock = SPINLOCK_INIT;

#include <net/socket.h>

#if OS01_HAS_NET
#include "lwip/err.h"     // err_t, ERR_OK, ERR_CLSD
#include "lwip/api.h"     // netconn_recv, netconn_write, netconn_delete, netbuf

// Weak fallback so host tests linking file.c without socket.c resolve cleanly.
// Strong implementation lives in kernel/net/socket.c.
__attribute__((weak)) void socket_free(socket_t *s)
{
    if (!s) return;
    if (s->rx_nb) netbuf_delete((struct netbuf *)s->rx_nb);
    if (s->conn) netconn_delete((struct netconn *)s->conn);
    kfree(s);
}
#endif /* OS01_HAS_NET */

// ── Allocate a file_t ──────────────────────────────────────
file_t *file_alloc(void)
{
    if (boot3_test_in_stdio_window())
        return NULL;
    file_t *f = (file_t *)calloc(1, sizeof(file_t));
    if (!f) return NULL;
    f->refcount = 1;
    mutex_init(&f->pos_lock);
    return f;
}

// ── Per-type close callbacks ────────────────────────────────

static void pipe_file_close(file_t *f)
{
    if (!f->pipe) return;
    pipe_t *p = f->pipe;
    int need_wake_r = 0, need_wake_w = 0;

    uint64_t flags = spin_lock_irqsave(&p->lock);
    if (f->flags == O_RDONLY) {
        p->readers--;
        if (p->readers == 0) need_wake_w = 1;
    } else {
        p->writers--;
        if (p->writers == 0) need_wake_r = 1;
    }
    int last = (p->readers == 0 && p->writers == 0);
    spin_unlock_irqrestore(&p->lock, flags);

    f->pipe = NULL;  // break link to avoid UAF from the other end
    if (need_wake_r) pipe_wake_readers(p);
    if (need_wake_w) pipe_wake_writers(p);
    if (last)         pipe_free(p);
}

static void pty_file_close(file_t *f)
{
    if (!f->pty) return;
    pty_t *pty = f->pty;
    // Hold pty_lock to prevent concurrent pty_alloc reusing this slot (SMP)
    uint64_t pty_flags = spin_lock_irqsave(&pty_lock);
    int need_rd_a = 0, need_wr_a = 0, need_rd_b = 0, need_wr_b = 0;

    if (f->type == FD_PTY_MASTER) {
        // master reads slave_to_master, writes master_to_slave
        if (pty->slave_to_master) {
            uint64_t fl = spin_lock_irqsave(&pty->slave_to_master->lock);
            pty->slave_to_master->readers--;           // master stopped reading
            need_wr_b = (pty->slave_to_master->readers == 0);
            spin_unlock_irqrestore(&pty->slave_to_master->lock, fl);
        }
        if (pty->master_to_slave) {
            uint64_t fl = spin_lock_irqsave(&pty->master_to_slave->lock);
            pty->master_to_slave->writers--;            // master stopped writing
            need_rd_a = (pty->master_to_slave->writers == 0);
            spin_unlock_irqrestore(&pty->master_to_slave->lock, fl);
        }
    } else { // FD_PTY_SLAVE
        // slave reads master_to_slave, writes slave_to_master
        if (pty->master_to_slave) {
            uint64_t fl = spin_lock_irqsave(&pty->master_to_slave->lock);
            pty->master_to_slave->readers--;            // slave stopped reading
            need_wr_a = (pty->master_to_slave->readers == 0);
            spin_unlock_irqrestore(&pty->master_to_slave->lock, fl);
        }
        if (pty->slave_to_master) {
            uint64_t fl = spin_lock_irqsave(&pty->slave_to_master->lock);
            pty->slave_to_master->writers--;            // slave stopped writing
            need_rd_b = (pty->slave_to_master->writers == 0);
            spin_unlock_irqrestore(&pty->slave_to_master->lock, fl);
        }
        uint64_t sl_fl = spin_lock_irqsave(&pty->state_lock);
        pty->pgrp = 0;  // reset on slave close
        spin_unlock_irqrestore(&pty->state_lock, sl_fl);
    }

    // Wake blocked sides
    if (need_rd_a) pipe_wake_readers(pty->master_to_slave);
    if (need_wr_a) pipe_wake_writers(pty->master_to_slave);
    if (need_rd_b) pipe_wake_readers(pty->slave_to_master);
    if (need_wr_b) pipe_wake_writers(pty->slave_to_master);

    // Check if both pipes are fully closed -> free them + reclaim slot
    int m2s_done = (!pty->master_to_slave->readers && !pty->master_to_slave->writers);
    int s2m_done = (!pty->slave_to_master->readers && !pty->slave_to_master->writers);
    // A master that never had a slave (e.g. the descriptor install
    // that followed the PTMX open failed) leaves the pty slot and
    // its two pipes allocated: the phantom "other end" counters
    // never reach zero.  Reclaim them so a failed install leaks
    // neither the pty nor its pipes.
    int master_without_slave =
        (f->type == FD_PTY_MASTER) && !pty->slave_opened;
    if ((m2s_done && s2m_done) || master_without_slave) {
        pipe_free(pty->master_to_slave);
        pipe_free(pty->slave_to_master);
        pty->master_to_slave = NULL;
        pty->slave_to_master = NULL;
        pty->allocated = false;  // slot reusable
    }

    spin_unlock_irqrestore(&pty_lock, pty_flags);
    f->pty = NULL;
}

static void vfs_dev_file_close(file_t *f)
{
    if (f->node) {
        vfs_file_release(f);
        devfs_release_file(f);
        vfs_node_put(f->node);
        f->node = NULL;
    }
}

#if OS01_HAS_NET
static void socket_file_close(file_t *f)
{
    if (f->sock) {
        socket_free(f->sock);
    }
}
#endif

static void (*const close_ops_table[])(file_t *) = {
    [FD_NONE]       = NULL,
    [FD_VFS]        = vfs_dev_file_close,
    [FD_PIPE]       = pipe_file_close,
    [FD_DEV]        = vfs_dev_file_close,
    [FD_PTY_MASTER] = pty_file_close,
    [FD_PTY_SLAVE]  = pty_file_close,
#if OS01_HAS_NET
    [FD_SOCKET]     = socket_file_close,
#else
    [FD_SOCKET]     = NULL,
#endif
};

// ── Release a file_t ────────────────────────────────────────
void file_free(file_t *f)
{
    if (!f) return;

    if (f->f_ops) {
        if (f->f_ops->close)
            f->f_ops->close(f);
    } else if ((unsigned)f->type < (sizeof(close_ops_table) / sizeof(close_ops_table[0])) &&
               close_ops_table[f->type]) {
        close_ops_table[f->type](f);
    }

    // Defensive fallback: if a hosttest/legacy caller attached f->node
    // without setting a VFS/DEV type, still release it cleanly.
    if (f->node) {
        vfs_file_release(f);
        devfs_release_file(f);
        vfs_node_put(f->node);
        f->node = NULL;
    }
    f->dev_private = NULL;
    f->fs_private = NULL;
    // Poison to catch use-after-free
    f->pipe = NULL;
    f->pty  = NULL;
    f->sock = NULL;
    f->unix_sock = NULL;
    free(f);
}

// ── file_t reference counting ──────────────────────────────
// NULL is a no-op for both (defensive: keeps failure paths and the
// procfs reader's "slot may be empty" guard from crashing).
// file_get is safe under any lock (pure atomic, never frees).
// file_put MUST NOT be called under fs->lock: a drop-to-zero enters
// file_free → pipe/pty/socket cleanup + wake.
void file_get(file_t *f)
{
    if (!f) return;
    __sync_add_and_fetch(&f->refcount, 1);
}

void file_put(file_t *f)
{
    if (!f) return;
    if (__sync_sub_and_fetch(&f->refcount, 1) == 0)
        file_free(f);
}

// ── Allocate a pipe ─────────────────────────────────────────
pipe_t *pipe_alloc(void)
{
    pipe_t *p = (pipe_t *)calloc(1, sizeof(pipe_t));
    if (!p) return NULL;
    p->buf = (char *)kmalloc(PIPE_SIZE);
    if (!p->buf) { free(p); return NULL; }
    p->readers = 1;
    p->writers = 1;
    spin_init(&p->lock);
    wait_queue_init(&p->read_wait);
    wait_queue_init(&p->write_wait);
    list_init(&p->read_poll);
    list_init(&p->write_poll);
    // Task 8: read_busy reservation fields.  calloc zeros memory so
    // read_busy==0 == "available" already.  Spinlocks/wait_queues must
    // still be initialized explicitly (calloc gives lock=0 == "locked").
    spin_init(&p->read_busy_lock);
    wait_queue_init(&p->read_busy_wq);
    return p;
}

// ── Release a pipe ──────────────────────────────────────────
void pipe_free(pipe_t *p)
{
    if (!p) return;
    kfree(p->buf);
    p->buf = NULL;
    free(p);
}

// ── Allocate a files_struct ─────────────────────────────────
files_t *files_alloc(void)
{
    files_t *fs = (files_t *)calloc(1, sizeof(files_t));
    if (!fs) return NULL;
    spin_init(&fs->lock);
    spin_init(&fs->kqueue_lock);
    list_init(&fs->kqueue_list);
    fs->kqueue_count = 0;
    fs->refcount = 1;            // caller holds the initial reference
    // Default cwd is root
    fs->cwd = strdup("/");
    if (!fs->cwd) { free(fs); return NULL; }
    return fs;
}

// ── Release entire fd table ─────────────────────────────────
void files_free(files_t *fs)
{
    if (!fs) return;
    // refcount==0 here: no concurrent readers, no lock needed.
    // Pass 1: tear down kqueues first so no knote holds a reference to
    // watched fds during Pass 2.
    for (int i = 0; i < NOFILE; i++) {
        if (fs->fd[i] && fs->fd[i]->type == FD_KQUEUE) {
            file_t *kf = fs->fd[i];
            fs->fd[i] = NULL;
            file_put(kf);
        }
    }
    // Pass 2: release all remaining descriptors.
    for (int i = 0; i < NOFILE; i++) {
        if (fs->fd[i]) {
            flock_release_file(fs, fs->fd[i]);
            file_put(fs->fd[i]);
            fs->fd[i] = NULL;
        }
    }
    kfree(fs->cwd);
    free(fs);
}

// ── Deep-copy fd table (for fork) ───────────────────────────
// Each file->refcount is incremented so the child shares the
// same open file descriptions with the parent.
files_t *files_dup(files_t *fs)
{
    if (!fs) return NULL;
    if (boot3_test_in_spawn_window() && boot3_test_fail_site("spawn-fds"))
        return NULL;

    files_t *new_fs = (files_t *)calloc(1, sizeof(files_t));
    if (!new_fs) return NULL;
    spin_init(&new_fs->lock);
    spin_init(&new_fs->kqueue_lock);
    list_init(&new_fs->kqueue_list);
    new_fs->kqueue_count = 0;
    new_fs->refcount = 1;

    new_fs->cwd = strdup(fs->cwd);
    if (!new_fs->cwd) { free(new_fs); return NULL; }

    // /proc readers may be concurrently files_get_file()'ing the source
    // table, so hold src->lock; file_get() is atomic and safe in-lock.
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    for (int i = 0; i < NOFILE; i++) {
        if (fs->fd[i]) {
            // BSD kqueue fds are NOT inherited across fork().
            if (fs->fd[i]->type == FD_KQUEUE)
                continue;
            file_get(fs->fd[i]);
            new_fs->fd[i] = fs->fd[i];
            new_fs->fd_flags[i] = fs->fd_flags[i];
        }
    }
    spin_unlock_irqrestore(&fs->lock, fl);
    return new_fs;
}

/* A slot is installable only when it holds no file and is not reserved
 * by a transactional install (files_install_pair).  Every allocation
 * and dup search uses this same predicate. */
static inline int fd_slot_free(const files_t *fs, uint32_t i)
{
    return fs->fd[i] == NULL && !fs->fd_reserved[i];
}

// ── Find lowest free fd slot ────────────────────────────────
// Install f into the lowest free slot of [min_fd, exclusive_limit).
//
// The upper bound is EXCLUSIVE and comes from the caller's snapshot
// of the task's RLIMIT_NOFILE soft limit (see <sched/resource.h>).
// The soft limit is snapshotted by the CALLER, before this function
// takes files_t.lock — the resource lock and the files lock are
// never held at the same time.
//
// Ownership: on success the caller's reference to f becomes the
// slot's reference (the caller must not release it).  On failure the
// reference is NOT taken — the caller keeps it and must release it.
int fd_alloc_limit(files_t *fs, file_t *f, uint32_t min_fd, uint32_t exclusive_limit)
{
    // A missing descriptor table is a per-process limit condition, not
    // a malformed request: every installation path reports it as
    // -EMFILE (do_pipe, open(), socket(), accept()).
    if (!fs) return -EMFILE;
    if (!f) return -EINVAL;

    // The fd array is the hard bound; a limit above it cannot widen it.
    if (exclusive_limit > NOFILE) exclusive_limit = NOFILE;

    uint64_t fl = spin_lock_irqsave(&fs->lock);
    int ret = -1;
    for (uint32_t i = min_fd; i < exclusive_limit; i++) {
        if (fd_slot_free(fs, i)) {
            fs->fd[i] = f;
            fs->fd_flags[i] = 0;
            ret = (int)i;
            break;
        }
    }
    spin_unlock_irqrestore(&fs->lock, fl);

    if (ret < 0) {
        log_debug("fd: no free slot in [%u,%u) — install refused\n",
                  min_fd, exclusive_limit);
        return -EMFILE;
    }
    return ret;
}

// Install f into the lowest free slot below the current task's
// RLIMIT_NOFILE soft limit.
int fd_alloc(files_t *fs, file_t *f)
{
    // Snapshot the soft limit under the task's resource lock and
    // release it BEFORE taking files_t.lock (lock order contract).
    uint64_t soft = task_nofile_soft_current();
    return fd_alloc_limit(fs, f, 0, (uint32_t)soft);
}

// ── Transactional pair install ──────────────────────────────
// Reserve two slots below exclusive_limit, copy their numbers to the
// user, then publish both fd[] entries in one critical section.  A
// failed copy releases the reservations; fd[] stays NULL throughout, so
// lookup/alloc/dup/fork never see a half-installed pair.
int files_install_pair(files_t *fs, file_t *first, file_t *second,
                       int *user_fds, uint32_t exclusive_limit)
{
    if (!fs) return -EMFILE;
    if (!first || !second || !user_fds) return -EINVAL;
    if (exclusive_limit > NOFILE) exclusive_limit = NOFILE;

    int slots[2] = { -1, -1 };
    int n = 0;

    uint64_t fl = spin_lock_irqsave(&fs->lock);
    for (uint32_t i = 0; i < exclusive_limit && n < 2; i++) {
        if (fd_slot_free(fs, i)) {
            fs->fd_reserved[i] = 1;
            slots[n++] = (int)i;
        }
    }
    spin_unlock_irqrestore(&fs->lock, fl);

    if (n < 2) {
        fl = spin_lock_irqsave(&fs->lock);
        if (n > 0) fs->fd_reserved[slots[0]] = 0;
        spin_unlock_irqrestore(&fs->lock, fl);
        log_debug("fd: pair install refused — need two slots below %u\n",
                  exclusive_limit);
        return -EMFILE;
    }

    int fds[2] = { slots[0], slots[1] };
    ssize_t rc = copy_to_user_ft(user_fds, fds, sizeof(fds));
    if (rc < 0) {
        fl = spin_lock_irqsave(&fs->lock);
        fs->fd_reserved[slots[0]] = 0;
        fs->fd_reserved[slots[1]] = 0;
        spin_unlock_irqrestore(&fs->lock, fl);
        return (int)rc;
    }

    fl = spin_lock_irqsave(&fs->lock);
    fs->fd[slots[0]] = first;
    fs->fd[slots[1]] = second;
    fs->fd_flags[slots[0]] = 0;
    fs->fd_flags[slots[1]] = 0;
    fs->fd_reserved[slots[0]] = 0;
    fs->fd_reserved[slots[1]] = 0;
    spin_unlock_irqrestore(&fs->lock, fl);
    return 0;
}

// ── Close a single fd ───────────────────────────────────────
void fd_close(files_t *fs, int fd)
{
    if (!fs || fd < 0 || fd >= NOFILE) return;

    file_t *f;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    f = fs->fd[fd];
    fs->fd[fd] = NULL;
    fs->fd_flags[fd] = 0;
    spin_unlock_irqrestore(&fs->lock, fl);

    if (f) {
        flock_release_file(fs, f);
        kqueue_notify_fd_close(fs, fd, f);
        file_put(f);   // outside lock: drop-to-zero → file_free
    }
}

int fd_get_flags(files_t *fs, int fd)
{
    if (!fs || fd < 0 || fd >= NOFILE) return -EBADF;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    int ret = fs->fd[fd] ? (int)fs->fd_flags[fd] : -EBADF;
    spin_unlock_irqrestore(&fs->lock, fl);
    return ret;
}

int fd_set_flags(files_t *fs, int fd, int flags)
{
    if (!fs || fd < 0 || fd >= NOFILE) return -EBADF;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    if (!fs->fd[fd]) {
        spin_unlock_irqrestore(&fs->lock, fl);
        return -EBADF;
    }
    fs->fd_flags[fd] = (uint8_t)(flags & FD_CLOEXEC);
    spin_unlock_irqrestore(&fs->lock, fl);
    return 0;
}

// ── files_t reference protocol ─────────────────────────────
// NULL is a no-op (defensive; mirrors file_get/file_put).
void files_pin(files_t *fs)
{
    if (!fs) return;
    __sync_add_and_fetch(&fs->refcount, 1);
}

// MUST NOT be called under task_list_lock/fs->lock/rq lock: drop-to-zero
// → synchronous files_free, which may block (netconn_delete → lwIP) and
// take file/pipe/pty locks.
void files_unpin(files_t *fs)
{
    if (!fs) return;
    if (__sync_sub_and_fetch(&fs->refcount, 1) == 0)
        files_free(fs);
}

// Locks fs->lock internally.  Caller must NOT already hold fs->lock
// (spinlock is non-reentrant).  Caller must hold a live files_t ref.
file_t *files_get_file(files_t *fs, int fd)
{
    if (!fs || fd < 0 || fd >= NOFILE) return NULL;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    file_t *f = fs->fd[fd];
    if (f) file_get(f);   // ref-bump inside the critical section
    spin_unlock_irqrestore(&fs->lock, fl);
    return f;
}

void files_put_file(file_t *f)
{
    file_put(f);
}

// ── Centralized dup (slot writers must hold fs->lock) ──────
// Shared install helper: the lowest free slot in [min_fd, limit).
// The caller holds no lock — files_t.lock is taken and released here.
static int fd_dup_install(files_t *fs, int oldfd, uint32_t min_fd, uint32_t limit)
{
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    file_t *f = fs->fd[oldfd];
    if (!f) { spin_unlock_irqrestore(&fs->lock, fl); return -EBADF; }

    int newfd = -1;
    for (uint32_t i = min_fd; i < limit; i++) {
        if (fd_slot_free(fs, i)) { newfd = (int)i; break; }
    }
    if (newfd < 0) { spin_unlock_irqrestore(&fs->lock, fl); return -EMFILE; }

    file_get(f);
    fs->fd[newfd] = f;
    fs->fd_flags[newfd] = 0;
    spin_unlock_irqrestore(&fs->lock, fl);
    return newfd;
}

// dup(): install a second descriptor for oldfd at the lowest free
// slot below the task's RLIMIT_NOFILE soft limit.
//
//   -EBADF  oldfd is not an open descriptor
//   -EMFILE no free slot below the soft limit
//
// The source descriptor is checked FIRST: an invalid or closed oldfd
// is -EBADF whatever the limit says.
int fd_dup(files_t *fs, int oldfd)
{
    if (!fs || oldfd < 0 || oldfd >= NOFILE)
        return -EBADF;

    // Snapshot the soft limit under the task's resource lock and
    // release it BEFORE taking files_t.lock (lock order contract).
    uint64_t soft = task_nofile_soft_current();
    uint32_t limit = (soft > NOFILE) ? NOFILE : (uint32_t)soft;

    return fd_dup_install(fs, oldfd, 0, limit);
}

// F_DUPFD / F_DUPFD_CLOEXEC: install a second descriptor for oldfd at
// the lowest free slot >= min_fd, bounded by the soft limit.
//
//   -EINVAL min_fd is not below the soft limit — the unreachable
//           minimum is reported BEFORE the source descriptor, as
//           POSIX/Linux do
//   -EBADF  oldfd is not an open descriptor
//   -EMFILE no free slot in [min_fd, soft)
//
// The errno is decided HERE, by the entry point that knows which
// syscall it serves: plain dup() and F_DUPFD differ exactly there.
int fd_dupfd(files_t *fs, int oldfd, int min_fd)
{
    if (min_fd < 0)
        return -EINVAL;

    // Snapshot the soft limit under the task's resource lock and
    // release it BEFORE taking files_t.lock (lock order contract).
    uint64_t soft = task_nofile_soft_current();
    uint32_t limit = (soft > NOFILE) ? NOFILE : (uint32_t)soft;

    // The requested minimum is validated FIRST: POSIX/Linux report
    // EINVAL for an unreachable minimum even when the source
    // descriptor is invalid.
    if ((uint32_t)min_fd >= limit)
        return -EINVAL;
    if (!fs || oldfd < 0 || oldfd >= NOFILE)
        return -EBADF;

    return fd_dup_install(fs, oldfd, (uint32_t)min_fd, limit);
}

// dup2(oldfd, newfd): install oldfd's file at newfd and release the
// descriptor previously installed there.
//
// The target range is validated BEFORE the old target is removed, so
// a rejected request never closes the descriptor that lives there.
// An already-open descriptor stays valid even when its number is
// above the current soft limit — but a NEW descriptor may not be
// installed above it.
int fd_dup2(files_t *fs, int oldfd, int newfd)
{
    if (!fs || oldfd < 0 || oldfd >= NOFILE || newfd < 0 || newfd >= NOFILE)
        return -EBADF;

    // oldfd == newfd installs nothing: the descriptor is already
    // there.  No limit check — an open descriptor stays valid.
    if (oldfd == newfd) {
        uint64_t fl = spin_lock_irqsave(&fs->lock);
        int ok = fs->fd[oldfd] != NULL;
        spin_unlock_irqrestore(&fs->lock, fl);
        return ok ? newfd : -EBADF;
    }

    // Snapshot the soft limit under the task's resource lock and
    // release it BEFORE taking files_t.lock (lock order contract).
    uint64_t soft = task_nofile_soft_current();
    if ((uint64_t)newfd >= soft)
        return -EBADF;   // target outside [0, soft) — old target kept

    file_t *old_target = NULL;
    uint64_t fl = spin_lock_irqsave(&fs->lock);
    file_t *f = fs->fd[oldfd];
    if (!f) { spin_unlock_irqrestore(&fs->lock, fl); return -EBADF; }
    /* Source and target range are validated first; a reserved target is
     * refused without closing whatever it will later hold. */
    if (fs->fd_reserved[newfd]) {
        spin_unlock_irqrestore(&fs->lock, fl);
        return -EBUSY;
    }
    file_get(f);
    old_target = fs->fd[newfd];
    fs->fd[newfd] = f;
    fs->fd_flags[newfd] = 0;
    spin_unlock_irqrestore(&fs->lock, fl);

    if (old_target) {
        flock_release_file(fs, old_target);
        kqueue_notify_fd_close(fs, newfd, old_target);
        files_put_file(old_target);   // outside lock
    }
    return newfd;
}

// ── Pipe helpers ──────────────────────────────────────────

static inline int pipe_empty(pipe_t *p)
{
    return p->head == p->tail;
}

static inline int pipe_full(pipe_t *p)
{
    return ((p->head + 1) % PIPE_SIZE) == p->tail;
}

static inline uint64_t pipe_free_space(pipe_t *p)
{
    return (uint64_t)((PIPE_SIZE - 1) - ((p->head - p->tail + PIPE_SIZE) % PIPE_SIZE));
}

// ── Pipe wake helpers ──────────────────────────────────────
// Caller must hold p->lock.  Wake one direct waiter + all poll
// entries.  Direct waiters use wait_queue_t (task_t.io_wait_node).
// Poll entries use a plain list_t (poll_wait_entry_t.node).
// Each poll entry cascades to wait_queue_wake_all(entry->poll_wq).

void pipe_wake_readers(pipe_t *p)
{
    wait_queue_wake_one(&p->read_wait);
    while (!list_is_empty(&p->read_poll)) {
        list_t *node = p->read_poll.next;
        list_del_init(node);
        poll_wait_entry_t *e = container_of(node, poll_wait_entry_t, node);
        wait_queue_wake_all(e->poll_wq);
    }
}

void pipe_wake_writers(pipe_t *p)
{
    wait_queue_wake_one(&p->write_wait);

    while (!list_is_empty(&p->write_poll)) {
        list_t *node = p->write_poll.next;
        list_del_init(node);
        poll_wait_entry_t *e = container_of(node, poll_wait_entry_t, node);
        wait_queue_wake_all(e->poll_wq);
    }
}

// ── Pipe read internal (blocking, exported for PTY) ─────────
//
// Task 8 (Cat C): three-phase + read_busy reservation + copy_to_user_ft_res.
//
// Concurrency contract:
//   The pipe is a 1-producer / 1-consumer ring buffer.  fork()/dup()
//   can share the read end across two tasks, so the "single reader"
//   guarantee is NOT structural.  We enforce it KERNEL-side: the
//   peek→copy→commit window is serialized by p->read_busy (Task 8a).
//
// Three phases:
//   (1) reserve   — acquire read_busy (blocks if another reader holds
//                   it; second reader blocks instead of racing tail)
//   (2) wait data — block on read_wait until pipe has data or writers
//                   reach 0; reservation held throughout
//   (3) peek      — under p->lock, copy ring→kernel bounce WITHOUT
//                   advancing tail (no consume; concurrent peek would
//                   corrupt tail)
//   (4) _ft_res   — copy_to_user_ft_res with on_fault callback that
//                   releases read_busy (NO p->lock held here, so fault
//                   safe; on fault tail is unchanged → data preserved)
//   (5) commit    — under p->lock, advance tail + wake writers
//   (6) release   — every exit path (EOF / -EINTR / -EFAULT / success)
//                   routes through out_release; the `released` flag
//                   guards against double-release when the fault cb
//                   already ran (pipe_read_release is itself
//                   idempotent — see below — but the flag is the
//                   contract that makes it auditable)
//
// pipe_read_release is lock-protected IDEMPOTENT: only clears+wakes
// when read_busy==1.  This is the by-construction safety against
// double-release (fault cb + out_release), not a comment.

// Bytes available in pipe (head != tail mod PIPE_SIZE).  Used by the
// peek phase to know how much to copy into the kernel bounce.
static inline size_t pipe_avail(pipe_t *p)
{
    return (p->head - p->tail + PIPE_SIZE) % PIPE_SIZE;
}

// Block until read_busy clears, then atomically set it.
// wait_queue_sleep uses current->io_wait_node; that node is FREE for
// re-use here because pipe_read_internal hasn't enqueued itself on
// read_wait yet (reservation is acquired FIRST).  The reserve loop
// wakes when pipe_read_release wakes read_busy_wq.
static void pipe_read_reserve(pipe_t *p)
{
    for (;;) {
        uint64_t flags = spin_lock_irqsave(&p->read_busy_lock);
        if (!p->read_busy) {
            p->read_busy = 1;
            spin_unlock_irqrestore(&p->read_busy_lock, flags);
            return;
        }
        spin_unlock_irqrestore(&p->read_busy_lock, flags);
        wait_queue_sleep(&p->read_busy_wq);
        // loop and re-check read_busy
    }
}

// Lock-protected idempotent release.  Safe to call from both the
// fault-cleanup path (longjmp from copy_to_user_ft_res) and the
// normal out_release path — only clears+wakes when read_busy==1.
// The `released` flag in pipe_read_rsv is the AUDITABLE contract on
// top of this; we still keep idempotency because it makes the
// callback safe even if someone adds a future release site.
static void pipe_read_release(pipe_t *p)
{
    uint64_t flags = spin_lock_irqsave(&p->read_busy_lock);
    if (p->read_busy) {
        p->read_busy = 0;
        spin_unlock_irqrestore(&p->read_busy_lock, flags);
        wait_queue_wake_all(&p->read_busy_wq);   // wake outside the lock
    } else {
        spin_unlock_irqrestore(&p->read_busy_lock, flags);
    }
}

// Forward declared here so pipe_read_release_cb can use it.  Full
// struct is defined inside pipe_read_internal below.
struct pipe_read_rsv {
    pipe_t *p;
    int    *released;
};

// on_fault callback for copy_to_user_ft_res — matches the
// void (*)(void *) signature the primitive requires.
static void pipe_read_release_cb(void *arg)
{
    struct pipe_read_rsv *r = (struct pipe_read_rsv *)arg;
    *r->released = 1;                  // out_release must NOT re-release
    pipe_read_release(r->p);           // idempotent: only clears when set
}

static int64_t pipe_read_flags(pipe_t *p, void *buf, uint64_t size, int nonblock)
{
    if (!p) return -1;
    if (!buf || size == 0) return -1;

    int released = 0;
    struct pipe_read_rsv rsv = { p, &released };

    pipe_read_reserve(p);

    int64_t result = 0;
    uint8_t *bounce = NULL;

    for (;;) {
        // ── Phase 2: wait for data ──────────────────────────
        // (Equivalent to the old block-for-data loop, but with the
        // read_busy reservation held so a concurrent reader cannot
        // race tail during peek→commit.)
        uint64_t flags = spin_lock_irqsave(&p->lock);

        if (!pipe_empty(p)) {
            spin_unlock_irqrestore(&p->lock, flags);
            break;
        }

        // Pipe empty — check if any writer still exists
        if (p->writers == 0) {
            spin_unlock_irqrestore(&p->lock, flags);
            result = 0;                       // EOF
            goto out_release;
        }

        if (nonblock) {
            spin_unlock_irqrestore(&p->lock, flags);
            result = -EAGAIN;
            goto out_release;
        }

        // Hold p->lock across wait-queue registration to enforce a single
        // lock order (p->lock -> wq->lock), matching pipe_wake_readers()
        // called under p->lock in pipe_write_impl(), while closing the
        // lost-wakeup race.
        {
            wait_queue_t *wq = &p->read_wait;
            uint64_t wq_flags = spin_lock_irqsave(&wq->lock);
            list_add_to_before(&wq->head, &current->io_wait_node);
            current->state = TASK_INTERRUPTIBLE;
            spin_unlock_irqrestore(&wq->lock, wq_flags);
            spin_unlock_irqrestore(&p->lock, flags);

            schedule();
            arch_local_irq_enable();
            {
                uint64_t dq_flags = spin_lock_irqsave(&wq->lock);
                if (!list_is_empty(&current->io_wait_node))
                    list_del_init(&current->io_wait_node);
                spin_unlock_irqrestore(&wq->lock, dq_flags);
            }
            current->state = TASK_RUNNING;
        }

        if (signal_wait_should_abort(current)) {
            result = -EINTR;
            goto out_release;
        }
    }

    // ── Phase 3: peek — copy ring→bounce WITHOUT advancing tail ──
    bounce = kmalloc(PIPE_SIZE);
    if (!bounce) {
        result = -ENOMEM;
        goto out_release;
    }
    size_t avail;
    {
        uint64_t flags = spin_lock_irqsave(&p->lock);
        avail = pipe_avail(p);
        if (avail > size) avail = size;
        // Linear copy if tail+avail <= PIPE_SIZE, else two halves
        if (p->tail + avail <= PIPE_SIZE) {
            memcpy(bounce, p->buf + p->tail, avail);
        } else {
            size_t first = PIPE_SIZE - p->tail;
            memcpy(bounce, p->buf + p->tail, first);
            memcpy(bounce + first, p->buf, avail - first);
        }
        spin_unlock_irqrestore(&p->lock, flags);
    }

    // ── Phase 4: _ft_res copy bounce→user with fault cleanup ──
    // NO pipe lock held here.  on_fault releases read_busy (tail
    // unchanged → no data lost).  If _ft succeeds, we commit.
    ssize_t rc = copy_to_user_ft_res(buf, bounce, avail,
                                     pipe_read_release_cb, &rsv);
    if (rc < 0) {
        // Fault cb already set *released=1 AND called pipe_read_release
        // (idempotent: cleared read_busy if set).  Do NOT release again.
        result = rc;
        goto out_release;
    }

    // ── Phase 5: commit — advance tail + wake writers ────────
    {
        uint64_t flags = spin_lock_irqsave(&p->lock);
        p->tail = (p->tail + avail) % PIPE_SIZE;
        pipe_wake_writers(p);
        spin_unlock_irqrestore(&p->lock, flags);
    }
    result = (int64_t)avail;

out_release:
    kfree(bounce);
    if (!released) {
        pipe_read_release(p);
    }
    return result;
}

// ── Per-file snapshot lifecycle (spec §6) ───────────────────
// Optional vfs_ops hooks for statistics filesystems: open_file
// generates the text once per open, read_file serves slices of that
// snapshot, release_file frees it.  All three are optional — NULL
// keeps the legacy behaviour for every existing filesystem, and the
// devfs per-device release protocol (struct devfs_ops.release_file)
// is independent of vfs_ops->release_file, so the two can never
// double-release one file.
int vfs_file_open(file_t *f)
{
    if (!f || !f->node || !f->node->f_ops || !f->node->f_ops->open_file)
        return 0;
    return f->node->f_ops->open_file(f);
}

int64_t vfs_file_read(file_t *f, uint64_t offset, uint64_t size, void *buf)
{
    if (!f || !f->node || !f->node->f_ops) return -1;
    if (f->node->f_ops->read_file)
        return f->node->f_ops->read_file(f, offset, size, buf);
    return vfs_read(f->node, offset, size, buf);
}

void vfs_file_release(file_t *f)
{
    if (!f || !f->node || !f->node->f_ops || !f->node->f_ops->release_file)
        return;
    f->node->f_ops->release_file(f);
}

// ── Read through a file descriptor ──────────────────────────
//
// Task 8 (Cat C): all read paths route user-space destinations through
// the kernel bounce (UACCESS_BOUNCE_SIZE) so the FS / lwIP callback
// never touches a user pointer.  Offset advances ONLY after a
// successful copy_to_user_ft; first-chunk fault returns -EFAULT,
// later-chunk fault returns the short count already committed.
//
//   FD_VFS / FD_DEV   — kmalloc(BOUNCE), vfs_read into kbuf, _ft to
//                       user; loop until vfs_read returns 0 or all
//                       bytes consumed
//   FD_PIPE / PTY     — pipe_read_internal (Task 8d three-phase +
//                       read_busy + _ft_res)
//   FD_SOCKET         — drain rx_nb cache OR netconn_recv into
//                       kbuf, _ft to user, advance rx_off only on
//                       success (per brief: "rx_off/netbuf 原样保留
//                       可重试" on _ft fault)
//
// Returns bytes read, 0 for EOF (pipe with no writers), or negative
// on error.
int64_t pipe_read_internal(pipe_t *p, void *buf, uint64_t size)
{
    return pipe_read_flags(p, buf, size, 0);
}

static int64_t vfs_dev_file_read(file_t *f, void *buf, uint64_t size)
{
#ifndef OS01_HOST_TEST
    if (!f->node || !f->node->f_ops ||
        (uint64_t)f->node->f_ops < ARCH_PAGE_OFFSET ||
        (!f->node->f_ops->read && !f->node->f_ops->read_file))
        return -1;
#else
    if (!f->node || !f->node->f_ops ||
        (!f->node->f_ops->read && !f->node->f_ops->read_file))
        return -1;
#endif
    int acc = f->flags & 3;
    if (!(acc == O_RDONLY || acc == O_RDWR))
        return -1;

    void *kbuf = kmalloc(UACCESS_BOUNCE_SIZE);
    if (!kbuf) return -1;

    bool lock_pos = (f->type == FD_VFS);
    if (lock_pos)
        mutex_lock(&f->pos_lock);

    uint64_t committed = 0;
    int64_t last_err = 0;
    for (;;) {
        uint64_t remaining = size - committed;
        if (remaining == 0) break;
        uint64_t chunk = remaining < UACCESS_BOUNCE_SIZE
                         ? remaining : UACCESS_BOUNCE_SIZE;

        int64_t n = vfs_file_read(f, f->offset, chunk, kbuf);
        if (n < 0) { last_err = n; break; }
        if (n == 0) break;
        if (f->type == FD_VFS && !f->node->f_ops->read_file)
            shared_backing_read_overlay(f->node, f->offset,
                                        (uint64_t)n, kbuf);

        void *dst = (uint8_t *)buf + committed;
        ssize_t rc = uaccess_prefault((uint64_t)dst, (size_t)n, true);
        if (rc == 0)
            rc = copy_to_user_ft(dst, kbuf, (size_t)n);
        if (rc < 0) {
            if (committed == 0) {
                if (lock_pos)
                    mutex_unlock(&f->pos_lock);
                kfree(kbuf);
                return rc;
            }
            break;
        }
        f->offset += (uint64_t)n;
        committed += (uint64_t)n;
        if ((uint64_t)n < chunk) break;
    }
    if (lock_pos)
        mutex_unlock(&f->pos_lock);
    kfree(kbuf);
    if (committed == 0 && last_err != 0) return last_err;
    return (int64_t)committed;
}

static int64_t pipe_file_read(file_t *f, void *buf, uint64_t size)
{
    return pipe_read_flags(f->pipe, buf, size, (f->flags & O_NONBLOCK) != 0);
}

static int64_t pty_master_file_read(file_t *f, void *buf, uint64_t size)
{
    if (!f->pty || !f->pty->slave_to_master) return -1;
    return pipe_read_flags(f->pty->slave_to_master, buf, size, (f->flags & O_NONBLOCK) != 0);
}

int __attribute__((weak)) tty_check_bg_access(int ctty_type, void *ctty_ptr,
                                              pid_t fg_pgrp, int sig)
{
    (void)ctty_type; (void)ctty_ptr; (void)fg_pgrp; (void)sig;
    return 0;
}

static int64_t pty_slave_file_read(file_t *f, void *buf, uint64_t size)
{
    if (!f->pty || !f->pty->master_to_slave) return -1;
    bool nonblock = (f->flags & O_NONBLOCK) != 0;
    pipe_t *p = f->pty->master_to_slave;

    /* Loop like tty_read: re-run the background check on every block
     * boundary, so a reader that was foreground when it blocked but was
     * moved to the background by tcsetpgrp cannot silently consume
     * data that arrives afterwards (POSIX SIGTTIN, Linux n_tty_read
     * re-checks per chunk too). */
    for (;;) {
        pid_t fg;
        {
            uint64_t fl = spin_lock_irqsave(&f->pty->state_lock);
            fg = f->pty->pgrp;
            spin_unlock_irqrestore(&f->pty->state_lock, fl);
        }
        int bgrc = tty_check_bg_access(CTTY_PTY, f->pty, fg, SIGTTIN);
        if (bgrc < 0)
            return bgrc;

        /* One nonblocking drain attempt; every outcome except
         * "empty, more coming" is final. */
        int64_t n = pipe_read_flags(p, buf, size, 1);
        if (n != -EAGAIN)
            return n;
        if (nonblock)
            return -EAGAIN;

        /* Block on the pipe wait queue (same lock order and wakeup
         * protocol as pipe_read_flags: p->lock -> wq->lock). */
        {
            uint64_t flags = spin_lock_irqsave(&p->lock);
            if (!pipe_empty(p) || p->writers == 0) {
                spin_unlock_irqrestore(&p->lock, flags);
                continue;      /* data or EOF landed: re-drain */
            }
            wait_queue_t *wq = &p->read_wait;
            uint64_t wq_flags = spin_lock_irqsave(&wq->lock);
            list_add_to_before(&wq->head, &current->io_wait_node);
            current->state = TASK_INTERRUPTIBLE;
            spin_unlock_irqrestore(&wq->lock, wq_flags);
            spin_unlock_irqrestore(&p->lock, flags);

            schedule();
            arch_local_irq_enable();
            {
                uint64_t dq_flags = spin_lock_irqsave(&wq->lock);
                if (!list_is_empty(&current->io_wait_node))
                    list_del_init(&current->io_wait_node);
                spin_unlock_irqrestore(&wq->lock, dq_flags);
            }
            current->state = TASK_RUNNING;
        }

        if (signal_wait_should_abort(current))
            return -EINTR;
    }
}

#if OS01_HAS_NET
static int64_t socket_file_read(file_t *f, void *buf, uint64_t size)
{
    socket_t *s = f->sock;
    if (!s || !s->conn) return -1;

    if (s->rx_nb) {
        struct netbuf *nb = (struct netbuf *)s->rx_nb;
        void *data; u16_t data_len;
        netbuf_data(nb, &data, &data_len);
        u16_t avail = (data_len > (u16_t)s->rx_off)
                      ? (u16_t)(data_len - s->rx_off) : 0;
        size_t copy = (avail < size) ? avail : size;
        if (copy > 0) {
            ssize_t rc = copy_to_user_ft(
                buf, (uint8_t *)data + s->rx_off, copy);
            if (rc < 0) return rc;
            s->rx_off += (int)copy;
            if (s->rx_off >= data_len) {
                s->rx_off = 0;
                if (netbuf_next(nb) < 0) {
                    netbuf_delete(nb);
                    s->rx_nb = NULL;
                }
            }
        }
        if (copy > 0) return (int64_t)copy;
        return -EAGAIN;
    }
    struct netbuf *nb;
    err_t err = netconn_recv((struct netconn *)s->conn, &nb);
    if (err == ERR_OK) {
        void *data; u16_t data_len;
        netbuf_data(nb, &data, &data_len);
        size_t copy = (data_len < size) ? data_len : size;
        if (copy > 0) {
            ssize_t rc = copy_to_user_ft(buf, data, copy);
            if (rc < 0) {
                netbuf_delete(nb);
                return rc;
            }
        }
        if (copy < data_len) {
            s->rx_nb = nb;
            s->rx_off = (int)copy;
        } else {
            if (netbuf_next(nb) >= 0) {
                s->rx_nb = nb;
                s->rx_off = 0;
            } else {
                netbuf_delete(nb);
            }
        }
        if (copy > 0) return (int64_t)copy;
        return -EAGAIN;
    }
    if (err == ERR_OS01_INTERRUPTED) return -EINTR;
    if (err == ERR_CLSD) return 0;
    if (err == ERR_WOULDBLOCK) return -EAGAIN;
    return -EIO;
}
#endif /* OS01_HAS_NET */

static int64_t (*const read_ops_table[])(file_t *, void *, uint64_t) = {
    [FD_NONE]       = NULL,
    [FD_VFS]        = vfs_dev_file_read,
    [FD_PIPE]       = pipe_file_read,
    [FD_DEV]        = vfs_dev_file_read,
    [FD_PTY_MASTER] = pty_master_file_read,
    [FD_PTY_SLAVE]  = pty_slave_file_read,
#if OS01_HAS_NET
    [FD_SOCKET]     = socket_file_read,
#else
    [FD_SOCKET]     = NULL,
#endif
};

int64_t fd_read(file_t *f, void *buf, uint64_t size)
{
    if (!f) return -1;

    /* Local endpoints own the zero-length/NULL contract: a valid socket
     * returns 0 for size == 0 even with a NULL buffer. */
    if ((f->type == FD_UNIX_SOCKET || wm_ctl_is_file(f)) &&
        f->f_ops && f->f_ops->read)
        return f->f_ops->read(f, buf, size);

    if (!buf || size == 0) return -1;

    if (f->f_ops)
        return f->f_ops->read ? f->f_ops->read(f, buf, size) : -1;
    if ((unsigned)f->type < (sizeof(read_ops_table) / sizeof(read_ops_table[0])) &&
        read_ops_table[f->type])
        return read_ops_table[f->type](f, buf, size);
    return -1;
}

// ── Pipe write internal (blocking, exported for PTY) ────────
//
// Task 8 (Cat C): the user source is staged into a kernel bounce
// buffer BEFORE we ever touch p->lock.  The write side is naturally
// copy-then-consume: once a byte is in the ring we never have to
// re-fetch it from user memory, so a fault on the user side just
// truncates the chunk and returns a short count — no data loss, no
// memcpy under lock.
//
// Pipe is small (PIPE_SIZE = 512B), so we can stack-allocate the
// bounce and stage at most one pipe-buffer's worth per call to the
// ring (the rest stays in the user pointer loop and is staged on
// retry).  This keeps the lock-held section minimal.
/* Syscall I/O can sleep for a cold input page. FD_VFS may hold pos_lock
 * here, ordered before all filesystem callbacks. A backing read works on
 * a vnode and has no path back to a file description's pos_lock. */
static ssize_t fd_copy_from_user(void *dst, const void *src, size_t len)
{
    int rc = uaccess_prefault((uint64_t)src, len, false);
    return rc == 0 ? copy_from_user_ft(dst, src, len) : rc;
}

static int64_t pipe_write_impl_src(pipe_t *p, const void *buf, uint64_t size,
                                   bool onlcr, bool from_user)
{
    if (!p) return -1;
    if (!buf || size == 0) return -1;

    uint8_t *bounce = kmalloc(PIPE_SIZE);
    if (!bounce) return -ENOMEM;

    uint64_t total = 0;
    int64_t ret = 0;

    for (;;) {
        // ── Stage: copy user→kernel bounce BEFORE taking p->lock ──
        // We copy at most one pipe buffer's worth per iteration
        // (the rest stays in the user pointer for the next loop).
        // copy_from_user_ft is fault-safe — longjmp on bad user ptr
        // returns -EFAULT without any state corruption here.
        uint64_t remaining = size - total;
        uint64_t want = remaining < PIPE_SIZE ? remaining : PIPE_SIZE;

        ssize_t rc;
        if (from_user) {
            rc = fd_copy_from_user(bounce,
                                   (const uint8_t *)buf + total,
                                   (size_t)want);
        } else {
            memcpy(bounce, (const uint8_t *)buf + total, (size_t)want);
            rc = (ssize_t)want;
        }
        if (rc < 0) {
            // Fault on the user source.  Whatever we already wrote
            // in earlier iterations stays in the pipe; return the
            // short count (or -EFAULT if nothing was written yet).
            ret = (total == 0) ? -EFAULT : (int64_t)total;
            goto out;
        }
        uint64_t staged = want;

        // ── Locked section: drain bounce into ring ─────────────
        uint64_t written = 0;
        uint64_t flags = spin_lock_irqsave(&p->lock);

        if (onlcr) {
            while (written < staged) {
                uint8_t ch = bounce[written];
                uint64_t free_sp = pipe_free_space(p);
                if (ch == '\n') {
                    if (free_sp < 2) break;
                    p->buf[p->head] = '\r';
                    p->head = (p->head + 1) % PIPE_SIZE;
                    p->buf[p->head] = '\n';
                    p->head = (p->head + 1) % PIPE_SIZE;
                } else {
                    if (free_sp < 1) break;
                    p->buf[p->head] = (char)ch;
                    p->head = (p->head + 1) % PIPE_SIZE;
                }
                written++;
            }
        } else {
            while (written < staged && !pipe_full(p)) {
                p->buf[p->head] = bounce[written++];
                p->head = (p->head + 1) % PIPE_SIZE;
            }
        }

        total += written;

        if (written > 0) {
            // Wrote some data — wake blocked readers, return or loop
            pipe_wake_readers(p);
            spin_unlock_irqrestore(&p->lock, flags);
            if (total == size) {
                ret = (int64_t)total;   // all consumed
                goto out;
            }
            continue;
        }

        // Pipe cannot accept the next byte.  Check if any reader still exists.
        if (p->readers == 0) {
            spin_unlock_irqrestore(&p->lock, flags);
            ret = -EPIPE;
            goto out;
        }

        // Hold p->lock across wait-queue registration to enforce a single
        // lock order (p->lock -> wq->lock), matching pipe_wake_writers()
        // called under p->lock in pipe_read_flags(), while closing the
        // lost-wakeup race.
        {
            wait_queue_t *wq = &p->write_wait;
            uint64_t wq_flags = spin_lock_irqsave(&wq->lock);
            list_add_to_before(&wq->head, &current->io_wait_node);
            current->state = TASK_INTERRUPTIBLE;
            spin_unlock_irqrestore(&wq->lock, wq_flags);
            spin_unlock_irqrestore(&p->lock, flags);

            schedule();
            arch_local_irq_enable();
            {
                uint64_t dq_flags = spin_lock_irqsave(&wq->lock);
                if (!list_is_empty(&current->io_wait_node))
                    list_del_init(&current->io_wait_node);
                spin_unlock_irqrestore(&wq->lock, dq_flags);
            }
            current->state = TASK_RUNNING;
        }

        if (signal_wait_should_abort(current)) {
            ret = -EINTR;
            goto out;
        }
    }

out:
    kfree(bounce);
    return ret;
}

int64_t pipe_write_internal(pipe_t *p, const void *buf, uint64_t size)
{
    return pipe_write_impl_src(p, buf, size, false, true);
}

// ── Write through a file descriptor ─────────────────────────
//
// Task 8 (Cat C): all write paths read user data into a kernel
// bounce (UACCESS_BOUNCE_SIZE) before handing it to the FS / lwIP
// callback.  The user pointer never reaches a callback that might
// dereference it.  For socket TX, lwIP never touches user memory
// at all — we hand it pure kernel memory via netconn_write_partly.
//
//   FD_VFS / FD_DEV   — kmalloc(BOUNCE), copy_from_user_ft → kbuf,
//                       vfs_write, loop until all bytes consumed
//   FD_PIPE / PTY     — pipe_write_internal (Task 8e staged _ft)
//   FD_SOCKET         — kmalloc(16KB), copy_from_user_ft → kbuf,
//                       netconn_write_partly (Task 8g chunked bounce)
//
// Returns bytes written or negative on error.
static int64_t vfs_dev_file_write(file_t *f, const void *buf, uint64_t size)
{
#ifndef OS01_HOST_TEST
    if (!f->node || !f->node->f_ops ||
        (uint64_t)f->node->f_ops < ARCH_PAGE_OFFSET ||
        !f->node->f_ops->write)
        return -1;
#else
    if (!f->node || !f->node->f_ops || !f->node->f_ops->write)
        return -1;
#endif
    int acc = f->flags & 3;
    if (!(acc == O_WRONLY || acc == O_RDWR))
        return -1;

    if (f->type == FD_VFS && (f->flags & O_APPEND)) {
        void *abuf = kmalloc(UACCESS_BOUNCE_SIZE);
        if (!abuf) return -ENOMEM;

        uint64_t chunk = size < UACCESS_BOUNCE_SIZE
                         ? size : UACCESS_BOUNCE_SIZE;

        ssize_t arc = fd_copy_from_user(abuf, buf, (size_t)chunk);
        if (arc < 0) { kfree(abuf); return arc; }

        mutex_lock(&f->pos_lock);
        int64_t n = vfs_append(f, chunk, abuf);
        if (n > 0) {
            uint64_t write_off = (f->offset >= (uint64_t)n)
                                     ? (f->offset - (uint64_t)n)
                                     : 0;
            shared_backing_write_overlay(f->node, write_off,
                                         (uint64_t)n, abuf);
        }
        mutex_unlock(&f->pos_lock);
        kfree(abuf);
        if (n < 0) return n;
        if (n == 0) return -1;
        return n;
    }

    void *kbuf = kmalloc(UACCESS_BOUNCE_SIZE);
    if (!kbuf) return -1;

    bool lock_pos = (f->type == FD_VFS);
    if (lock_pos) {
        mutex_lock(&f->pos_lock);
        int seal_rc = tmpfs_node_check_write_seals(f->node, f->offset, size, false);
        if (seal_rc < 0) {
            mutex_unlock(&f->pos_lock);
            kfree(kbuf);
            return seal_rc;
        }
    }

    uint64_t committed = 0;
    for (;;) {
        uint64_t remaining = size - committed;
        if (remaining == 0) break;
        uint64_t chunk = remaining < UACCESS_BOUNCE_SIZE
                         ? remaining : UACCESS_BOUNCE_SIZE;

        ssize_t rc = fd_copy_from_user(
            kbuf, (const uint8_t *)buf + committed, (size_t)chunk);
        if (rc < 0) {
            if (committed == 0) {
                if (lock_pos)
                    mutex_unlock(&f->pos_lock);
                kfree(kbuf);
                return rc;
            }
            break;
        }

        int64_t n = vfs_write(f->node, f->offset, chunk, kbuf);
        if (n <= 0) {
            if (committed == 0) {
                if (lock_pos)
                    mutex_unlock(&f->pos_lock);
                kfree(kbuf);
                return (n < 0) ? n : -1;
            }
            break;
        }
        if (f->type == FD_VFS)
            shared_backing_write_overlay(f->node, f->offset,
                                         (uint64_t)n, kbuf);
        f->offset += (uint64_t)n;
        committed += (uint64_t)n;
        if ((uint64_t)n < chunk) break;
    }
    if (lock_pos)
        mutex_unlock(&f->pos_lock);
    kfree(kbuf);
    if (committed == 0) return -1;
    return (int64_t)committed;
}

static int64_t pipe_file_write(file_t *f, const void *buf, uint64_t size)
{
    return pipe_write_internal(f->pipe, buf, size);
}

static int64_t pty_master_file_write(file_t *f, const void *buf, uint64_t size)
{
    if (!f->pty || !f->pty->master_to_slave) return -1;
    if (!buf || size == 0) return -1;

    pty_t *pty = f->pty;
    tcflag_t lflag;
    cc_t vintr, vquit, vsusp;
    {
        uint64_t fl = spin_lock_irqsave(&pty->state_lock);
        lflag = pty->term.c_lflag;
        vintr = pty->term.c_cc[VINTR];
        vquit = pty->term.c_cc[VQUIT];
        vsusp = pty->term.c_cc[VSUSP];
        spin_unlock_irqrestore(&pty->state_lock, fl);
    }

    if (!(lflag & ISIG))
        return pipe_write_internal(pty->master_to_slave, buf, size);

    uint8_t kbuf[128];
    uint64_t total_consumed = 0;

    while (total_consumed < size) {
        uint64_t rem = size - total_consumed;
        size_t chunk = rem < sizeof(kbuf) ? (size_t)rem : sizeof(kbuf);
        ssize_t rc = fd_copy_from_user(kbuf,
                                       (const uint8_t *)buf + total_consumed,
                                       chunk);
        if (rc < 0)
            return (total_consumed == 0) ? -EFAULT : (int64_t)total_consumed;

        size_t seg_start = 0;
        for (size_t i = 0; i < chunk; i++) {
            uint8_t c = kbuf[i];
            int sig = 0;
            if (vintr != 0 && c == vintr)
                sig = SIGINT;
            else if (vquit != 0 && c == vquit)
                sig = SIGQUIT;
            else if (vsusp != 0 && c == vsusp)
                sig = SIGTSTP;

            if (sig != 0) {
                if (i > seg_start) {
                    int64_t wr = pipe_write_impl_src(pty->master_to_slave,
                                                     kbuf + seg_start,
                                                     i - seg_start,
                                                     false, false);
                    if (wr < 0)
                        return (total_consumed == 0) ? wr : (int64_t)total_consumed;
                    total_consumed += (uint64_t)wr;
                    if ((size_t)wr < i - seg_start)
                        return (int64_t)total_consumed;
                }
                uint64_t fl = spin_lock_irqsave(&pty->state_lock);
                pid_t pgrp = pty->pgrp;
                spin_unlock_irqrestore(&pty->state_lock, fl);
                if (pgrp > 0)
                    signal_pgrp(pgrp, sig);
                total_consumed++;
                seg_start = i + 1;
            }
        }

        if (seg_start < chunk) {
            int64_t wr = pipe_write_impl_src(pty->master_to_slave,
                                             kbuf + seg_start,
                                             chunk - seg_start,
                                             false, false);
            if (wr < 0)
                return (total_consumed == 0) ? wr : (int64_t)total_consumed;
            total_consumed += (uint64_t)wr;
            if ((size_t)wr < chunk - seg_start)
                return (int64_t)total_consumed;
        }
    }

    return (int64_t)total_consumed;
}

static int64_t pty_slave_file_write(file_t *f, const void *buf, uint64_t size)
{
    if (!f->pty || !f->pty->slave_to_master) return -1;
    tcflag_t oflag, lflag;
    pid_t fg;
    uint64_t fl = spin_lock_irqsave(&f->pty->state_lock);
    oflag = f->pty->term.c_oflag;
    lflag = f->pty->term.c_lflag;
    fg    = f->pty->pgrp;
    spin_unlock_irqrestore(&f->pty->state_lock, fl);
    if (lflag & TOSTOP) {
        int bgrc = tty_check_bg_access(CTTY_PTY, f->pty, fg, SIGTTOU);
        if (bgrc < 0)
            return bgrc;
    }
    return pipe_write_impl_src(f->pty->slave_to_master, buf, size,
                               (oflag & (OPOST | ONLCR)) == (OPOST | ONLCR),
                               true);
}

#if OS01_HAS_NET
static int64_t socket_file_write(file_t *f, const void *buf, uint64_t size)
{
    socket_t *s = f->sock;
    if (!s || !s->conn) return -EIO;
    if (signal_wait_should_abort(current)) return -EINTR;

    uint8_t *kbuf = kmalloc(16 * 1024);
    if (!kbuf) return -ENOMEM;

    uint64_t committed = 0;
    int64_t ret = 0;
    while (committed < size) {
        uint64_t remaining = size - committed;
        uint64_t chunk = remaining < (16 * 1024)
                         ? remaining : (16 * 1024);

        ssize_t rc = fd_copy_from_user(
            kbuf, (const uint8_t *)buf + committed, (size_t)chunk);
        if (rc < 0) {
            if (committed == 0) ret = -EFAULT;
            else ret = (int64_t)committed;
            break;
        }

        size_t written = 0;
        err_t err = netconn_write_partly(
            (struct netconn *)s->conn, kbuf, (size_t)chunk,
            NETCONN_COPY, &written);
        if (err != ERR_OK) {
            if (committed == 0) {
                if (err == ERR_WOULDBLOCK) ret = -EAGAIN;
                else if (err == ERR_OS01_INTERRUPTED) ret = -EINTR;
                else ret = -EIO;
            } else {
                ret = (int64_t)committed;
            }
            break;
        }
        committed += written;
        f->offset += written;
        if (written < chunk) break;
        if (signal_wait_should_abort(current)) {
            ret = (committed == 0) ? -EINTR : (int64_t)committed;
            break;
        }
    }
    kfree(kbuf);
    if (ret < 0) return ret;
    return (int64_t)committed;
}
#endif /* OS01_HAS_NET */

static int64_t (*const write_ops_table[])(file_t *, const void *, uint64_t) = {
    [FD_NONE]       = NULL,
    [FD_VFS]        = vfs_dev_file_write,
    [FD_PIPE]       = pipe_file_write,
    [FD_DEV]        = vfs_dev_file_write,
    [FD_PTY_MASTER] = pty_master_file_write,
    [FD_PTY_SLAVE]  = pty_slave_file_write,
#if OS01_HAS_NET
    [FD_SOCKET]     = socket_file_write,
#else
    [FD_SOCKET]     = NULL,
#endif
};

int64_t fd_write(file_t *f, const void *buf, uint64_t size)
{
    if (!f) return -1;

    /* Same local-endpoint contract as fd_read. */
    if ((f->type == FD_UNIX_SOCKET || wm_ctl_is_file(f)) &&
        f->f_ops && f->f_ops->write)
        return f->f_ops->write(f, buf, size);

    if (!buf || size == 0) return -1;

    if (f->f_ops)
        return f->f_ops->write ? f->f_ops->write(f, buf, size) : -1;
    if ((unsigned)f->type < (sizeof(write_ops_table) / sizeof(write_ops_table[0])) &&
        write_ops_table[f->type])
        return write_ops_table[f->type](f, buf, size);
    return -1;
}

// ── Weak stubs for pty ioctls (real impl in pty.c) ─
__attribute__((weak)) int pty_ioctl(pty_t *pty, int cmd, void *arg)
{
    (void)pty; (void)cmd; (void)arg;
    return -ENOTTY;
}

__attribute__((weak)) int pty_slave_ioctl(pty_t *pty, int cmd, void *arg)
{
    (void)pty; (void)cmd; (void)arg;
    return -ENOTTY;
}

__attribute__((weak)) int pty_master_ioctl(pty_t *pty, int cmd, void *arg)
{
    if (!pty) return -ENOTTY;
    if (cmd == TCGETS) {
        if (!arg) return -EFAULT;
        if (!syscall_check_user_range((uint64_t)arg,
                                      sizeof(struct termios), true))
            return -EFAULT;
        {
            struct termios kterm;
            uint64_t fl = spin_lock_irqsave(&pty->state_lock);
            memcpy(&kterm, &pty->term, sizeof(kterm));
            spin_unlock_irqrestore(&pty->state_lock, fl);
            ssize_t user_copy_rc = copy_to_user_ft(arg, &kterm, sizeof(kterm));
            if (user_copy_rc < 0) return user_copy_rc;
        }
        return 0;
    }
    return pty_ioctl(pty, cmd, arg);
}

static int64_t vfs_dev_file_ioctl(file_t *f, int cmd, void *arg)
{
    if (!f->node) return -ENOTTY;
    return devfs_ioctl_file(f, cmd, arg);
}

static int64_t pty_master_file_ioctl(file_t *f, int cmd, void *arg)
{
    if (!f->pty) return -ENOTTY;
    return pty_master_ioctl(f->pty, cmd, arg);
}

static int64_t pty_slave_file_ioctl(file_t *f, int cmd, void *arg)
{
    if (!f->pty) return -ENOTTY;
    return pty_slave_ioctl(f->pty, cmd, arg);
}

static int64_t (*const ioctl_ops_table[])(file_t *, int, void *) = {
    [FD_NONE]       = NULL,
    [FD_VFS]        = vfs_dev_file_ioctl,
    [FD_PIPE]       = NULL,
    [FD_DEV]        = vfs_dev_file_ioctl,
    [FD_PTY_MASTER] = pty_master_file_ioctl,
    [FD_PTY_SLAVE]  = pty_slave_file_ioctl,
    [FD_SOCKET]     = NULL,
};

// ── ioctl through a file descriptor ───────────────────────
int64_t fd_ioctl(file_t *f, int cmd, void *arg)
{
    if (!f) return -EBADF;

    if (f->f_ops)
        return f->f_ops->ioctl ? f->f_ops->ioctl(f, cmd, arg) : -ENOTTY;
    if ((unsigned)f->type < (sizeof(ioctl_ops_table) / sizeof(ioctl_ops_table[0])) &&
        ioctl_ops_table[f->type])
        return ioctl_ops_table[f->type](f, cmd, arg);
    return -ENOTTY;
}

// ── Create a pipe ──────────────────────────────────────────
// Returns 0 on success, fills fds[0] = read end, fds[1] = write end.
//
// Both ends must fit below the task's RLIMIT_NOFILE soft limit.  A
// pipe needs TWO slots: when the second install fails, the first
// slot is rolled back and BOTH file objects are released exactly
// once by reference count — the pipe's own reference is dropped by
// the last file release, so it is never freed twice.
int64_t do_pipe_flags(int *user_fds, int flags)
{
    if (!current->files) return -EMFILE;
    if (flags & ~(O_CLOEXEC | O_NONBLOCK)) return -EINVAL;

    pipe_t *p = pipe_alloc();
    if (!p) return -ENOMEM;

    int extra = flags & O_NONBLOCK;

    // Reader file
    file_t *rf = file_alloc();
    if (!rf) { pipe_free(p); return -ENOMEM; }
    rf->type = FD_PIPE;
    rf->pipe = p;
    rf->flags = O_RDONLY | extra;
    rf->refcount = 1;

    // Writer file
    file_t *wf = file_alloc();
    if (!wf) { file_free(rf); pipe_free(p); return -ENOMEM; }
    wf->type = FD_PIPE;
    wf->pipe = p;
    wf->flags = O_WRONLY | extra;
    wf->refcount = 1;

    // Snapshot the soft limit once: both slots are judged by the same
    // snapshot (the resource lock is released before files_t.lock).
    uint64_t soft = task_nofile_soft_current();
    uint32_t limit = (soft > NOFILE) ? NOFILE : (uint32_t)soft;

    int rfd = fd_alloc_limit(current->files, rf, 0, limit);
    int wfd = fd_alloc_limit(current->files, wf, 0, limit);
    if (rfd < 0 || wfd < 0) {
        // Roll back completely: the installed end is closed (which
        // releases its file reference), the other end is released
        // here.  Each file object is released exactly once.
        if (rfd >= 0) fd_close(current->files, rfd);
        else           file_put(rf);
        if (wfd >= 0) fd_close(current->files, wfd);
        else           file_put(wf);
        log_debug("pipe: install refused — need two slots below %u\n", limit);
        return -EMFILE;
    }

    // Cat B write-back: copy fds to user via _ft.  On _ft failure,
    // H10 rollback: close both fds only — the last close auto-frees
    // the pipe via file_free (file.c:64).  Do NOT pipe_free() explicitly
    // (would double-free: the file_t for the LAST-closed end owns the
    // pipe refcount, and pipe_free()'s kfree(p->buf)/free(p) runs from
    // inside file_free's refcount==0 path).  The first fd_close drops
    // the reader ref to 0; the second drops the writer ref to 0 and
    // triggers file_free → kfree(pipe->buf) → kfree(pipe).  After
    // rollback, the pipe is gone and both fds are gone — clean.
    int fds[2] = { rfd, wfd };
    {
        ssize_t user_copy_rc = copy_to_user_ft(user_fds, fds, sizeof(fds));
        if (user_copy_rc < 0) {
            fd_close(current->files, rfd);
            fd_close(current->files, wfd);
            return user_copy_rc;
        }
    }

    debug_fs("pipe: pid=%d fds=[%d,%d]\n",
                  (int)current->pid, rfd, wfd);
    return 0;
}

int64_t do_pipe(int *user_fds)
{
    return do_pipe_flags(user_fds, 0);
}
