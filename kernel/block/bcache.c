// kernel/block/bcache.c — ARCH-6 blockdev sector cache.
//
// Design: docs/superpowers/specs/2026-11-07-arch6-fs-concurrency-blockcache-design.md §5.
//
// Key contract: physical-disk (dev, lba) keys only — the blockdev wrapper
// never feeds partition devices in (their ops forward to the parent's
// wrapper, so physical blocks converge on the disk's key).
//
// Concurrency (spec §5.3):
//   - bcache_lock (irqsave) guards hash/LRU/refcnt/flags; no I/O, no
//     allocation, no other lock nesting inside it.
//   - data_lock (per-buffer irqsave) only wraps the 512-byte memcpy —
//     sector-atomic copy for unlocked raw readers/writers.
//   - BUSY is an exclusive maintenance reservation (fill / flush-drain /
//     evict).  A reservation is published with the caller's pin held, so
//     a waiter that sees BUSY and later finds the key valid can pin the
//     buffer that the maintainer kept for it.
//   - Waits use the ARM → recheck handshake: release bcache_lock, keep
//     local IRQs off across the window, wait_queue_arm, re-take the lock
//     and recheck (reserving in the same critical section when the
//     condition is satisfiable), release, then decide about schedule();
//     wait_queue_disarm after return, then restore IRQs.  Wakes run
//     outside bcache_lock.
//
// Task scope note: this file grows across Tasks 4/5/6 — Task 4 has the
// read core (free-list allocation only, exhaustion returns -ENOMEM);
// write/flush arrive in Task 5, LRU eviction + exhaustion wait in Task 6.

#include <block/bcache.h>
#include <block/blockdev.h>
#include <sync/wait.h>
#include <sync/lockdep.h>
#include <sync/conc_point.h>
#include <arch/irq.h>
#include <sched/task.h>      // schedule() for the BUSY wait path
#include <memory/slab.h>
#include <core/debug.h>
#include <string.h>
#include <errno.h>

// ── Buffer metadata ───────────────────────────────────────────────────
enum bcache_flags {
    BC_VALID   = 1u << 0,
    BC_DIRTY   = 1u << 1,
    BC_BUSY    = 1u << 2,
    BC_LLINKED = 1u << 3,   // buffer is on the LRU list
    BC_DROPPED = 1u << 4,   // device dropped while in-flight; reclaim on last release
};

typedef struct bcache_buf {
    struct bcache_buf *hash_next;
    struct bcache_buf *lru_next, *lru_prev;
    struct block_device *dev;
    uint64_t    lba;
    uint32_t    flags;
    int         refcnt;
    spinlock_T  data_lock;
    uint8_t    *data;       // points into the shared data pool
} bcache_buf_t;

// ── Pool state (all under bcache_lock) ────────────────────────────────
// kmalloc() caps individual allocations at 1 MiB (slab.c), so both the
// metadata and sector-data pools are allocated in <= 1 MiB chunks.
#define BCACHE_DATA_CHUNK_BUFS 2048u         // 2048 * 512 B = 1 MiB per chunk
#define BCACHE_DATA_CHUNKS     (BCACHE_BUFS / BCACHE_DATA_CHUNK_BUFS)
#define BCACHE_META_CHUNK_BUFS 8192u         // 8192 * sizeof(bcache_buf_t) <= 512 KiB
#define BCACHE_META_CHUNKS     (BCACHE_BUFS / BCACHE_META_CHUNK_BUFS)

_Static_assert((BCACHE_BUFS % BCACHE_DATA_CHUNK_BUFS) == 0,
               "BCACHE_BUFS must be a multiple of BCACHE_DATA_CHUNK_BUFS");
_Static_assert((BCACHE_BUFS % BCACHE_META_CHUNK_BUFS) == 0,
               "BCACHE_BUFS must be a multiple of BCACHE_META_CHUNK_BUFS");
_Static_assert(sizeof(bcache_buf_t) * BCACHE_META_CHUNK_BUFS <= 1048576u,
               "bcache metadata chunk exceeds kmalloc 1 MiB limit");

static bcache_buf_t *g_buf_chunks[BCACHE_META_CHUNKS];
static uint8_t      *g_data_chunks[BCACHE_DATA_CHUNKS];

static inline bcache_buf_t *bcache_buf_at(int idx)
{
    return &g_buf_chunks[(uint32_t)idx / BCACHE_META_CHUNK_BUFS]
                        [(uint32_t)idx % BCACHE_META_CHUNK_BUFS];
}
static bcache_buf_t *g_hash[BCACHE_BUCKETS];
static bcache_buf_t *g_free_stack[BCACHE_BUFS];
static int           g_free_top;
static bcache_buf_t *g_lru_head, *g_lru_tail;
static spinlock_T    g_bcache_lock;
static wait_queue_t  g_bcache_wq;
static int           g_bcache_ready = 0;

// Per-device waiter attribution for bcache_debug_stats (armed, not yet
// cleaned wait ops).  The cache keys on physical disks only, so a small
// table is plenty.
#define BCACHE_WAITER_SLOTS 16
static struct {
    struct block_device *dev;
    uint32_t             armed;
} g_waiter_tab[BCACHE_WAITER_SLOTS];

static inline uint32_t bcache_hash(struct block_device *dev, uint64_t lba)
{
    uint64_t h = (uint64_t)(uintptr_t)dev ^ (lba * 0x9E3779B97F4A7C15ULL);
    return (uint32_t)((h >> 13) & (BCACHE_BUCKETS - 1));
}

static inline int bcache_key_eq(const bcache_buf_t *b, struct block_device *dev, uint64_t lba)
{
    return b->dev == dev && b->lba == lba;
}

static void bcache_lru_remove(bcache_buf_t *b)
{
    if (!(b->flags & BC_LLINKED))
        return;                        // not on the list (free slot)
    b->flags &= ~BC_LLINKED;
    if (b->lru_prev) b->lru_prev->lru_next = b->lru_next;
    else             g_lru_head = b->lru_next;
    if (b->lru_next) b->lru_next->lru_prev = b->lru_prev;
    else             g_lru_tail = b->lru_prev;
    b->lru_next = b->lru_prev = NULL;
}

static void bcache_lru_push_front(bcache_buf_t *b)
{
    b->flags |= BC_LLINKED;
    b->lru_prev = NULL;
    b->lru_next = g_lru_head;
    if (g_lru_head) g_lru_head->lru_prev = b;
    g_lru_head = b;
    if (!g_lru_tail) g_lru_tail = b;
}

// ── Init ──────────────────────────────────────────────────────────────
int bcache_init(void)
{
    if (g_bcache_ready)
        return 0;

    // Metadata and data pools are allocated in <= 1 MiB chunks outside any
    // lock.  On failure free everything allocated so far — never half-publish.
    bcache_buf_t *meta_chunks[BCACHE_META_CHUNKS] = { 0 };
    uint8_t *data_chunks[BCACHE_DATA_CHUNKS] = { 0 };

    for (uint32_t c = 0; c < BCACHE_META_CHUNKS; c++) {
        meta_chunks[c] = kmalloc(sizeof(bcache_buf_t) * BCACHE_META_CHUNK_BUFS);
        if (!meta_chunks[c]) {
            for (uint32_t j = 0; j < c; j++)
                kfree(meta_chunks[j]);
            debug_block("bcache: metadata pool allocation failed\n");
            return -ENOMEM;
        }
        memset(meta_chunks[c], 0, sizeof(bcache_buf_t) * BCACHE_META_CHUNK_BUFS);
    }

    for (uint32_t c = 0; c < BCACHE_DATA_CHUNKS; c++) {
        data_chunks[c] = kmalloc((size_t)BCACHE_SECTOR * BCACHE_DATA_CHUNK_BUFS);
        if (!data_chunks[c]) {
            for (uint32_t j = 0; j < c; j++)
                kfree(data_chunks[j]);
            for (uint32_t j = 0; j < BCACHE_META_CHUNKS; j++)
                kfree(meta_chunks[j]);
            debug_block("bcache: data pool allocation failed\n");
            return -ENOMEM;
        }
    }

#ifdef CONFIG_KERNEL_LOCKDEP
    static lockdep_class_key_t bcache_data_lock_key = {
        "bcache->data_lock", __FILE__, __LINE__, 0, LOCKDEP_KIND_SPIN, 0
    };
#endif
    for (uint32_t c = 0; c < BCACHE_META_CHUNKS; c++) {
        g_buf_chunks[c] = meta_chunks[c];
        lockdep_register_range(meta_chunks[c],
                               sizeof(bcache_buf_t) * BCACHE_META_CHUNK_BUFS,
                               &bcache_data_lock_key);
    }
    for (uint32_t c = 0; c < BCACHE_DATA_CHUNKS; c++)
        g_data_chunks[c] = data_chunks[c];

    for (int i = 0; i < BCACHE_BUFS; i++) {
        bcache_buf_t *b = bcache_buf_at(i);
        uint32_t dc = (uint32_t)i / BCACHE_DATA_CHUNK_BUFS;
        uint32_t di = (uint32_t)i % BCACHE_DATA_CHUNK_BUFS;
        b->data         = g_data_chunks[dc] + (size_t)di * BCACHE_SECTOR;
        spin_init(&b->data_lock);
        g_free_stack[i] = b;
    }
    g_free_top = BCACHE_BUFS;
    for (int i = 0; i < BCACHE_BUCKETS; i++)
        g_hash[i] = NULL;
    g_lru_head = g_lru_tail = NULL;
    spin_init(&g_bcache_lock);
    wait_queue_init(&g_bcache_wq);
    g_bcache_ready = 1;
    return 0;
}

// ── Internal helpers (caller holds g_bcache_lock) ─────────────────────
static bcache_buf_t *bcache_hash_lookup(struct block_device *dev, uint64_t lba)
{
    bcache_buf_t *b = g_hash[bcache_hash(dev, lba)];
    while (b) {
        if (bcache_key_eq(b, dev, lba)) return b;
        b = b->hash_next;
    }
    return NULL;
}

static void bcache_hash_insert(bcache_buf_t *b)
{
    uint32_t h = bcache_hash(b->dev, b->lba);
    b->hash_next   = g_hash[h];
    g_hash[h]      = b;
}

static void bcache_hash_remove(bcache_buf_t *b)
{
    bcache_buf_t **pp = &g_hash[bcache_hash(b->dev, b->lba)];
    while (*pp) {
        if (*pp == b) {
            *pp = b->hash_next;
            b->hash_next = NULL;
            return;
        }
        pp = &(*pp)->hash_next;
    }
}

// Pool candidate for reuse: a free slot, or the least-recently-used
// entry that is unpinned and not BUSY (pinned entries in between are
// skipped — the caller handles dirty write-back).  Lock held.
static bcache_buf_t *bcache_pick_candidate(void)
{
    if (g_free_top > 0)
        return g_free_stack[--g_free_top];
    for (bcache_buf_t *v = g_lru_tail; v; v = v->lru_prev)
        if (v->refcnt == 0 && !(v->flags & BC_BUSY))
            return v;
    return NULL;
}

static int bcache_pool_has_candidate(void)
{
    if (g_free_top > 0)
        return 1;
    for (bcache_buf_t *v = g_lru_tail; v; v = v->lru_prev)
        if (v->refcnt == 0 && !(v->flags & BC_BUSY))
            return 1;
    return 0;
}

static void bcache_return_slot(bcache_buf_t *b)
{
    b->dev   = NULL;
    b->lba   = 0;
    b->flags = 0;
    b->refcnt = 0;
    g_free_stack[g_free_top++] = b;
}

static inline int bcache_maybe_reclaim_dropped_locked(bcache_buf_t *b)
{
    if ((b->flags & BC_DROPPED) && b->refcnt == 0 && !(b->flags & BC_BUSY)) {
        bcache_hash_remove(b);
        bcache_lru_remove(b);
        bcache_return_slot(b);
        return 1;
    }
    return 0;
}

static void bcache_waiter_add(struct block_device *dev)
{
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    for (int i = 0; i < BCACHE_WAITER_SLOTS; i++) {
        if (g_waiter_tab[i].dev == dev || !g_waiter_tab[i].dev) {
            g_waiter_tab[i].dev = dev;
            g_waiter_tab[i].armed++;
            break;
        }
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);
}

static void bcache_waiter_sub(struct block_device *dev)
{
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    for (int i = 0; i < BCACHE_WAITER_SLOTS; i++) {
        if (g_waiter_tab[i].dev == dev && g_waiter_tab[i].armed > 0) {
            g_waiter_tab[i].armed--;
            break;
        }
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);
}

// Publish a BUSY reservation for a missing key on a taken slot: hashes
// the BUSY entry with the caller's pin already held.  Caller picked the
// slot (free or evictable LRU tail) under the lock.
static void bcache_publish_on(bcache_buf_t *b, struct block_device *dev, uint64_t lba)
{
    if (b->dev)
        bcache_hash_remove(b);          // evicted victim: leave its old key
    bcache_lru_remove(b);
    b->dev    = dev;
    b->lba    = lba;
    b->flags  = BC_BUSY;
    b->refcnt = 1;                      // caller's pin
    bcache_hash_insert(b);
    bcache_lru_push_front(b);
}

// Allocate a slot for (dev, lba) and publish it BUSY with the caller's
// pin.  Handles LRU eviction of a dirty victim (write-back outside every
// lock, old key held BUSY so it cannot be re-published underneath us) and
// pool exhaustion (ARM→recheck wait for a candidate).
//
// Returns the published buffer, or NULL:
//   *err == 0        — the key already exists / appeared: caller retries
//   *err != 0        — victim write-back failed: error propagated
static bcache_buf_t *bcache_alloc_for_key(struct block_device *dev, uint64_t lba,
                                          int *err)
{
    *err = 0;
    uint64_t irq = arch_local_irq_save();
    for (;;) {
        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        if (bcache_hash_lookup(dev, lba)) {
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            arch_local_irq_restore(irq);
            return NULL;                // key exists: caller retries
        }
        bcache_buf_t *victim = bcache_pick_candidate();
        if (!victim) {
            // Exhausted: every slot is pinned or BUSY.  Wait for a pin
            // release / BUSY clear / slot return, reserving nothing — the
            // retry re-picks atomically under the lock.
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            bcache_waiter_add(dev);
            wait_queue_arm(&g_bcache_wq);

            flags = spin_lock_irqsave(&g_bcache_lock);
            int have = bcache_pool_has_candidate();
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            if (have) {
                wait_queue_disarm();
                bcache_waiter_sub(dev);
                continue;               // retry the pick in the outer loop
            }
            schedule();
            wait_queue_disarm();
            bcache_waiter_sub(dev);
            continue;
        }

        if (!(victim->flags & BC_DIRTY) ||
            (victim->dev && (victim->dev->unplugged || !victim->dev->present ||
                             !victim->dev->ops || !victim->dev->ops->write))) {
            // Clean victim, free slot, or dirty slot belonging to an unplugged
            // device: discard without writeback and transform in place.
            victim->flags &= ~BC_DIRTY;
            bcache_publish_on(victim, dev, lba);
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            arch_local_irq_restore(irq);
            return victim;
        }

        // Dirty victim: hold its OLD key (and any contiguous dirty,
        // unpinned, non-BUSY followers up to BCACHE_WRITEBACK_MAX_SECTORS)
        // BUSY so sequential streams coalesce into 64 KiB bursts instead
        // of single-sector writebacks.  Write back outside every lock with
        // local IRQs enabled.
        struct block_device *vdev = victim->dev;
        uint64_t           vlba = victim->lba;
        victim->flags |= BC_BUSY;
        uint32_t run_len = 1u;
        for (uint32_t k = 1u; k < BCACHE_WRITEBACK_MAX_SECTORS; k++) {
            if (vlba + k < vlba)
                break;
            bcache_buf_t *nb = bcache_hash_lookup(vdev, vlba + k);
            if (!nb || !(nb->flags & BC_DIRTY) ||
                (nb->flags & BC_BUSY) || nb->refcnt != 0)
                break;
            nb->flags |= BC_BUSY;
            run_len++;
        }
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        arch_local_irq_restore(irq);

        int ret;
        if (run_len == 1u) {
            ret = vdev->ops->write(vdev, vlba, 1u, victim->data);
        } else {
            uint8_t *staging = kmalloc((size_t)run_len * BCACHE_SECTOR);
            if (!staging) {
                // OOM fallback: release follower reservations and write victim alone.
                flags = spin_lock_irqsave(&g_bcache_lock);
                for (uint32_t k = 1u; k < run_len; k++) {
                    bcache_buf_t *nb = bcache_hash_lookup(vdev, vlba + k);
                    if (nb)
                        nb->flags &= ~BC_BUSY;
                }
                spin_unlock_irqrestore(&g_bcache_lock, flags);
                wait_queue_wake_all(&g_bcache_wq);
                run_len = 1u;
                ret = vdev->ops->write(vdev, vlba, 1u, victim->data);
            } else {
                memcpy(staging, victim->data, BCACHE_SECTOR);
                for (uint32_t k = 1u; k < run_len; k++) {
                    flags = spin_lock_irqsave(&g_bcache_lock);
                    bcache_buf_t *nb = bcache_hash_lookup(vdev, vlba + k);
                    const uint8_t *src = nb ? nb->data : NULL;
                    spin_unlock_irqrestore(&g_bcache_lock, flags);
                    if (src)
                        memcpy(staging + (size_t)k * BCACHE_SECTOR, src, BCACHE_SECTOR);
                }
                ret = vdev->ops->write(vdev, vlba, run_len, staging);
                kfree(staging);
            }
        }

        irq = arch_local_irq_save();
        flags = spin_lock_irqsave(&g_bcache_lock);
        for (uint32_t k = 1u; k < run_len; k++) {
            bcache_buf_t *nb = bcache_hash_lookup(vdev, vlba + k);
            if (nb) {
                nb->flags &= ~BC_BUSY;
                if (ret == 0)
                    nb->flags &= ~BC_DIRTY;
                (void)bcache_maybe_reclaim_dropped_locked(nb);
            }
        }
        // Re-check the requested key: it may have been published while
        // the write-back ran.  If so, release the victim (DIRTY cleared —
        // the write succeeded) and let the caller hit it.
        if ((ret == 0 || (victim->flags & BC_DROPPED)) && bcache_hash_lookup(dev, lba)) {
            victim->flags &= ~(BC_BUSY | BC_DIRTY);
            (void)bcache_maybe_reclaim_dropped_locked(victim);
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            wait_queue_wake_all(&g_bcache_wq);
            arch_local_irq_restore(irq);
            return NULL;                // key exists: caller retries
        }
        victim->flags &= ~BC_BUSY;
        if (ret == 0 || (victim->flags & BC_DROPPED)) {
            // Transform the victim into the requested key (if dropped, discard old dirty data).
            victim->flags &= ~(BC_DROPPED | BC_DIRTY);
            bcache_publish_on(victim, dev, lba);
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            wait_queue_wake_all(&g_bcache_wq);
            arch_local_irq_restore(irq);
            return victim;
        }
        // Failure: old key/data/DIRTY preserved, BUSY released.
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        wait_queue_wake_all(&g_bcache_wq);
        arch_local_irq_restore(irq);
        *err = ret;
        return NULL;
    }
}

// Success finish for a fill/complete: data already in the buffer.
// Keeps the caller's pin; clears BUSY and sets VALID.
static void bcache_fill_success(bcache_buf_t *b)
{
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    b->flags &= ~BC_BUSY;
    if (!(b->flags & BC_DROPPED))
        b->flags |= BC_VALID;
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    CONC_SCHED_POINT("bcache_busy_post_clear");
    wait_queue_wake_all(&g_bcache_wq);
}

// Failure reclaim: the reservation owner releases everything — hash entry
// revoked, slot returned, pin and BUSY dropped, waiters retried.
static void bcache_fill_failed(bcache_buf_t *b)
{
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    bcache_hash_remove(b);
    bcache_lru_remove(b);
    b->refcnt--;                        // release the owner's pin
    bcache_return_slot(b);
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    wait_queue_wake_all(&g_bcache_wq);
}

// Pin a clean, valid buffer and copy the sector out under data_lock.
static void bcache_pin_copy_out(bcache_buf_t *b, void *out)
{
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    b->refcnt++;
    bcache_lru_remove(b);
    bcache_lru_push_front(b);
    spin_unlock_irqrestore(&g_bcache_lock, flags);

    uint64_t dflags = spin_lock_irqsave(&b->data_lock);
    memcpy(out, b->data, BCACHE_SECTOR);
    spin_unlock_irqrestore(&b->data_lock, dflags);

    flags = spin_lock_irqsave(&g_bcache_lock);
    int last = (--b->refcnt == 0);
    if (last)
        (void)bcache_maybe_reclaim_dropped_locked(b);
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    if (last)
        wait_queue_wake_all(&g_bcache_wq);
}

// Drop our pin, waking pin-waiters when it reaches zero.
static void bcache_unpin(bcache_buf_t *b)
{
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    int last = (--b->refcnt == 0);
    if (last)
        (void)bcache_maybe_reclaim_dropped_locked(b);
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    if (last)
        wait_queue_wake_all(&g_bcache_wq);
}

// Wait until the key is no longer BUSY, then pin the entry in the same
// critical section that observed the condition (spec §5.3: a waiter that
// can progress reserves in that lock).  Returns the pinned buffer with
// *out_flags sampled; only VALID entries are pinned.
static bcache_buf_t *bcache_wait_key_ready(struct block_device *dev, uint64_t lba)
{
    uint64_t irq = arch_local_irq_save();   // held across the whole window
    for (;;) {
        bcache_buf_t *b;
        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        b = bcache_hash_lookup(dev, lba);
        if (b && (b->flags & BC_BUSY)) {
            // Not satisfiable yet: ARM (with the metadata lock released,
            // IRQs still off), then recheck; a satisfiable recheck
            // reserves in that critical section.
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            CONC_SCHED_POINT("bcache_busy_pre_arm");
            bcache_waiter_add(dev);
            wait_queue_arm(&g_bcache_wq);

            flags = spin_lock_irqsave(&g_bcache_lock);
            b = bcache_hash_lookup(dev, lba);
            int ready = (b && !(b->flags & BC_BUSY) && (b->flags & BC_VALID));
            int gone   = (b == NULL);
            if (ready)
                b->refcnt++;               // reserve now, in this lock
            spin_unlock_irqrestore(&g_bcache_lock, flags);

            if (ready || gone) {
                // Satisfied (reserve done above) or the reservation was
                // reclaimed by a failed fill — either way there is no
                // future producer for this window: never schedule.
                wait_queue_disarm();
                bcache_waiter_sub(dev);
                arch_local_irq_restore(irq);
                return ready ? b : NULL;
            }
            schedule();
            wait_queue_disarm();
            bcache_waiter_sub(dev);
            continue;                      // full recheck from the top
        }
        if (b && (b->flags & BC_VALID)) {
            b->refcnt++;                   // reserve in this lock
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            arch_local_irq_restore(irq);
            return b;                      // pinned
        }
        // Key vanished (failed fill reclaimed it): retry from the top —
        // never treat a failed fill's contents as a hit.
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        arch_local_irq_restore(irq);
        return NULL;
    }
}

#ifdef OS01_HOST_TEST
static void (*bc_post_lookup_hook)(struct block_device *, uint64_t);
void bcache_test_set_post_lookup_hook(void (*fn)(struct block_device *,
                                                 uint64_t))
{
    bc_post_lookup_hook = fn;
}
#endif

// ── Read path ─────────────────────────────────────────────────────────
int bcache_read_sector(struct block_device *dev, uint64_t lba, void *buf)
{
    if (!g_bcache_ready)
        return -ENOMEM;
    if (dev && dev->unplugged)
        return -EIO;
    if (!dev || !dev->present || !buf)
        return -EINVAL;
    if (dev->sector_size != BCACHE_SECTOR)
        return -EINVAL;

    for (;;) {
        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        bcache_buf_t *b = bcache_hash_lookup(dev, lba);
        if (b && (b->flags & BC_BUSY)) {
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            b = bcache_wait_key_ready(dev, lba);
            if (!b)
                continue;                  // key vanished: retry the lookup
            bcache_pin_copy_out(b, buf);
            bcache_unpin(b);
            return 0;
        }
        if (b && (b->flags & BC_VALID)) {
            b->refcnt++;                   // pin under the metadata lock:
            bcache_lru_remove(b);          // an unlocked pin lets a concurrent
            bcache_lru_push_front(b);      // eviction transform the buffer
            spin_unlock_irqrestore(&g_bcache_lock, flags);
#ifdef OS01_HOST_TEST
            if (bc_post_lookup_hook)
                bc_post_lookup_hook(dev, lba);
#endif
            CONC_SCHED_POINT("bcache_pre_data_lock");
            uint64_t dflags = spin_lock_irqsave(&b->data_lock);
            memcpy(buf, b->data, BCACHE_SECTOR);
            spin_unlock_irqrestore(&b->data_lock, dflags);

            flags = spin_lock_irqsave(&g_bcache_lock);
            int last = (--b->refcnt == 0);
            if (last)
                (void)bcache_maybe_reclaim_dropped_locked(b);
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            if (last)
                wait_queue_wake_all(&g_bcache_wq);
            return 0;
        }

        // Missing: allocate (with LRU eviction / exhaustion wait), fill
        // outside the lock.
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        int aerr = 0;
        b = bcache_alloc_for_key(dev, lba, &aerr);
        if (!b) {
            if (aerr)
                return aerr;
            continue;                      // key appeared: retry the lookup
        }

        int ret = dev->ops->read(dev, lba, 1, b->data);   // raw ops: no recursion
        if (ret != 0) {
            bcache_fill_failed(b);
            return ret;
        }
        bcache_fill_success(b);            // keeps our pin, clears BUSY

        uint64_t dflags = spin_lock_irqsave(&b->data_lock);
        memcpy(buf, b->data, BCACHE_SECTOR);
        spin_unlock_irqrestore(&b->data_lock, dflags);

        bcache_unpin(b);
        return 0;
    }
}

// Non-blocking slot pick for speculative follower reservation during a
// multi-sector read/readahead burst (caller holds g_bcache_lock).
// Never sleeps or triggers dirty writeback.
static bcache_buf_t *bcache_try_pick_clean_slot(void)
{
    if (g_free_top > 0)
        return g_free_stack[--g_free_top];
    bcache_buf_t *v = g_lru_tail;
    for (int steps = 0; v && steps < 8; steps++, v = v->lru_prev) {
        if (!(v->flags & (BC_BUSY | BC_DIRTY)) && v->refcnt == 0)
            return v;
    }
    return NULL;
}

// Reclaim followers [1..run_len-1] after a failed or OOM-aborted batch read.
static void bcache_reclaim_followers(struct block_device *dev, uint64_t lba0,
                                     uint32_t run_len)
{
    if (run_len <= 1u)
        return;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    for (uint32_t k = 1u; k < run_len; k++) {
        bcache_buf_t *nb = bcache_hash_lookup(dev, lba0 + k);
        if (nb) {
            bcache_hash_remove(nb);
            bcache_lru_remove(nb);
            bcache_return_slot(nb);
        }
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    wait_queue_wake_all(&g_bcache_wq);
}

int bcache_read_sectors(struct block_device *dev, uint64_t lba,
                        uint32_t count, void *buf)
{
    if (!g_bcache_ready)
        return -ENOMEM;
    if (dev && dev->unplugged)
        return -EIO;
    if (!dev || !dev->present || (count > 0 && !buf))
        return -EINVAL;
    if (dev->sector_size != BCACHE_SECTOR)
        return -EINVAL;
    if (count == 0)
        return 0;
    if (count == 1)
        return bcache_read_sector(dev, lba, buf);

    uint8_t *out = (uint8_t *)buf;
    for (uint32_t i = 0; i < count; ) {
        uint64_t cur_lba = lba + i;
        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        bcache_buf_t *b = bcache_hash_lookup(dev, cur_lba);
        if (b && (b->flags & BC_BUSY)) {
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            b = bcache_wait_key_ready(dev, cur_lba);
            if (!b)
                continue;                  // key vanished: retry
            bcache_pin_copy_out(b, out + (size_t)i * BCACHE_SECTOR);
            bcache_unpin(b);
            i++;
            continue;
        }
        if (b && (b->flags & BC_VALID)) {
            b->refcnt++;
            bcache_lru_remove(b);
            bcache_lru_push_front(b);
            spin_unlock_irqrestore(&g_bcache_lock, flags);

            uint64_t dflags = spin_lock_irqsave(&b->data_lock);
            memcpy(out + (size_t)i * BCACHE_SECTOR, b->data, BCACHE_SECTOR);
            spin_unlock_irqrestore(&b->data_lock, dflags);

            flags = spin_lock_irqsave(&g_bcache_lock);
            int last = (--b->refcnt == 0);
            if (last)
                (void)bcache_maybe_reclaim_dropped_locked(b);
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            if (last)
                wait_queue_wake_all(&g_bcache_wq);
            i++;
            continue;
        }
        spin_unlock_irqrestore(&g_bcache_lock, flags);

        // Cache miss at cur_lba: reserve head via full allocation path
        // (handles dirty LRU eviction and pool exhaustion wait).
        int aerr = 0;
        bcache_buf_t *b0 = bcache_alloc_for_key(dev, cur_lba, &aerr);
        if (!b0) {
            if (aerr)
                return aerr;
            continue;                      // key appeared: retry
        }

        // Coalesce contiguous missing demand sectors plus bounded sequential
        // readahead (when reading >= 4 sectors, e.g. 4 KiB filesystem blocks).
        uint32_t rem = count - i;
        uint32_t target_run = rem;
        if (count >= 4u && target_run < BCACHE_READ_MAX_SECTORS)
            target_run = BCACHE_READ_MAX_SECTORS;
        if (target_run > BCACHE_READ_MAX_SECTORS)
            target_run = BCACHE_READ_MAX_SECTORS;
        if (dev->sector_count > cur_lba) {
            uint64_t avail = dev->sector_count - cur_lba;
            if ((uint64_t)target_run > avail)
                target_run = (uint32_t)avail;
        } else {
            target_run = 1u;
        }

        uint32_t run_len = 1u;
        if (target_run > 1u) {
            flags = spin_lock_irqsave(&g_bcache_lock);
            while (run_len < target_run) {
                uint64_t next_lba = cur_lba + run_len;
                if (bcache_hash_lookup(dev, next_lba))
                    break;
                bcache_buf_t *nb = bcache_try_pick_clean_slot();
                if (!nb)
                    break;
                bcache_publish_on(nb, dev, next_lba);
                run_len++;
            }
            spin_unlock_irqrestore(&g_bcache_lock, flags);
        }

        if (run_len == 1u) {
            int ret = dev->ops->read(dev, cur_lba, 1u, b0->data);
            if (ret != 0) {
                bcache_fill_failed(b0);
                return ret;
            }
            bcache_fill_success(b0);
            uint64_t dflags = spin_lock_irqsave(&b0->data_lock);
            memcpy(out + (size_t)i * BCACHE_SECTOR, b0->data, BCACHE_SECTOR);
            spin_unlock_irqrestore(&b0->data_lock, dflags);
            bcache_unpin(b0);
            i++;
            continue;
        }

        uint8_t *staging = kmalloc((size_t)run_len * BCACHE_SECTOR);
        if (!staging) {
            // OOM fallback: drop followers and read head sector alone.
            bcache_reclaim_followers(dev, cur_lba, run_len);
            int ret = dev->ops->read(dev, cur_lba, 1u, b0->data);
            if (ret != 0) {
                bcache_fill_failed(b0);
                return ret;
            }
            bcache_fill_success(b0);
            uint64_t dflags = spin_lock_irqsave(&b0->data_lock);
            memcpy(out + (size_t)i * BCACHE_SECTOR, b0->data, BCACHE_SECTOR);
            spin_unlock_irqrestore(&b0->data_lock, dflags);
            bcache_unpin(b0);
            i++;
            continue;
        }

        int ret = dev->ops->read(dev, cur_lba, run_len, staging);
        if (ret != 0) {
            kfree(staging);
            bcache_reclaim_followers(dev, cur_lba, run_len);
            // If speculative readahead extended past the demand range, retry
            // the head demand sector alone so readahead never injects errors.
            if (run_len > rem) {
                ret = dev->ops->read(dev, cur_lba, 1u, b0->data);
                if (ret == 0) {
                    bcache_fill_success(b0);
                    uint64_t dflags = spin_lock_irqsave(&b0->data_lock);
                    memcpy(out + (size_t)i * BCACHE_SECTOR, b0->data, BCACHE_SECTOR);
                    spin_unlock_irqrestore(&b0->data_lock, dflags);
                    bcache_unpin(b0);
                    i++;
                    continue;
                }
            }
            bcache_fill_failed(b0);
            return ret;
        }

        // Copy fetched sectors into their BUSY-pinned cache buffers, then
        // publish VALID and release BUSY + our pins in one lock acquire.
        memcpy(b0->data, staging, BCACHE_SECTOR);
        for (uint32_t k = 1u; k < run_len; k++) {
            flags = spin_lock_irqsave(&g_bcache_lock);
            bcache_buf_t *nb = bcache_hash_lookup(dev, cur_lba + k);
            uint8_t *dst = nb ? nb->data : NULL;
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            if (dst)
                memcpy(dst, staging + (size_t)k * BCACHE_SECTOR, BCACHE_SECTOR);
        }

        uint32_t demand_filled = (run_len < rem) ? run_len : rem;
        memcpy(out + (size_t)i * BCACHE_SECTOR, staging,
               (size_t)demand_filled * BCACHE_SECTOR);

        flags = spin_lock_irqsave(&g_bcache_lock);
        b0->flags &= ~BC_BUSY;
        if (!(b0->flags & BC_DROPPED))
            b0->flags |= BC_VALID;
        b0->refcnt--;
        (void)bcache_maybe_reclaim_dropped_locked(b0);
        for (uint32_t k = 1u; k < run_len; k++) {
            bcache_buf_t *nb = bcache_hash_lookup(dev, cur_lba + k);
            if (nb) {
                nb->flags &= ~BC_BUSY;
                if (!(nb->flags & BC_DROPPED))
                    nb->flags |= BC_VALID;
                nb->refcnt--;
                (void)bcache_maybe_reclaim_dropped_locked(nb);
            }
        }
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        wait_queue_wake_all(&g_bcache_wq);

        kfree(staging);
        i += demand_filled;
    }
    return 0;
}

// ── Wait helpers for the write/flush paths ────────────────────────────

// Reserve the key BUSY (no pin of our own) for exclusive maintenance.
// Returns the buffer with BUSY held (entry stable: BUSY blocks eviction
// and new pins), or NULL when the key vanished.  When the recheck finds
// the key free, BUSY is taken in that same critical section.
static bcache_buf_t *bcache_reserve_key_busy(struct block_device *dev, uint64_t lba)
{
    uint64_t irq = arch_local_irq_save();
    for (;;) {
        bcache_buf_t *b;
        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        b = bcache_hash_lookup(dev, lba);
        if (!b) {
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            arch_local_irq_restore(irq);
            return NULL;
        }
        if (!(b->flags & BC_BUSY)) {
            b->flags |= BC_BUSY;               // reserve in this lock
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            arch_local_irq_restore(irq);
            return b;
        }
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        bcache_waiter_add(dev);
        wait_queue_arm(&g_bcache_wq);

        flags = spin_lock_irqsave(&g_bcache_lock);
        b = bcache_hash_lookup(dev, lba);
        int gone = (b == NULL);
        int free_ = (b && !(b->flags & BC_BUSY));
        if (free_)
            b->flags |= BC_BUSY;
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        if (gone || free_) {
            wait_queue_disarm();
            bcache_waiter_sub(dev);
            arch_local_irq_restore(irq);
            return free_ ? b : NULL;
        }
        schedule();
        wait_queue_disarm();
        bcache_waiter_sub(dev);
        // loop: full recheck
    }
}

// Wait for the in-flight pins on our BUSY-reserved buffer to drain.  The
// buffer is stable while BUSY is held.  An already-zero pin count (or one
// observed on the post-ARM recheck) proceeds without scheduling.
static void bcache_wait_buf_pins_released(bcache_buf_t *b)
{
    uint64_t irq = arch_local_irq_save();
    for (;;) {
        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        int drained = (b->refcnt == 0);
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        if (drained) {
            arch_local_irq_restore(irq);
            return;
        }
        bcache_waiter_add(b->dev);
        wait_queue_arm(&g_bcache_wq);

        flags = spin_lock_irqsave(&g_bcache_lock);
        drained = (b->refcnt == 0);
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        if (drained) {
            wait_queue_disarm();
            bcache_waiter_sub(b->dev);
            arch_local_irq_restore(irq);
            return;
        }
        schedule();
        wait_queue_disarm();
        bcache_waiter_sub(b->dev);
    }
}

// ── Write path ────────────────────────────────────────────────────────
int bcache_write_sector(struct block_device *dev, uint64_t lba, const void *buf)
{
    if (!g_bcache_ready)
        return -ENOMEM;
    if (dev && dev->unplugged)
        return -EIO;
    if (!dev || !dev->present || !buf)
        return -EINVAL;
    if (dev->sector_size != BCACHE_SECTOR)
        return -EINVAL;

    for (;;) {
        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        bcache_buf_t *b = bcache_hash_lookup(dev, lba);
        if (b && (b->flags & BC_BUSY)) {
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            // Wait for exclusive access, then mutate the pinned buffer.
            b = bcache_reserve_key_busy(dev, lba);
            if (!b)
                continue;                  // key vanished: retry
            uint64_t dflags = spin_lock_irqsave(&b->data_lock);
            memcpy(b->data, buf, BCACHE_SECTOR);
            spin_unlock_irqrestore(&b->data_lock, dflags);
            flags = spin_lock_irqsave(&g_bcache_lock);
            b->flags &= ~BC_BUSY;
            if (!(b->flags & BC_DROPPED))
                b->flags |= BC_VALID | BC_DIRTY;
            (void)bcache_maybe_reclaim_dropped_locked(b);
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            wait_queue_wake_all(&g_bcache_wq);
            return 0;
        }
        if (b) {
            // Valid hit: pin, copy under data_lock, commit flags.
            b->refcnt++;
            bcache_lru_remove(b);
            bcache_lru_push_front(b);
            spin_unlock_irqrestore(&g_bcache_lock, flags);

            uint64_t dflags = spin_lock_irqsave(&b->data_lock);
            memcpy(b->data, buf, BCACHE_SECTOR);
            spin_unlock_irqrestore(&b->data_lock, dflags);

            flags = spin_lock_irqsave(&g_bcache_lock);
            if (!(b->flags & BC_DROPPED))
                b->flags |= BC_VALID | BC_DIRTY;   // bitwise: keep any new BUSY
            int last = (--b->refcnt == 0);
            if (last)
                (void)bcache_maybe_reclaim_dropped_locked(b);
            spin_unlock_irqrestore(&g_bcache_lock, flags);
            if (last)
                wait_queue_wake_all(&g_bcache_wq);
            return 0;
        }

        // Missing key: allocate (with LRU eviction / exhaustion wait) —
        // a whole sector write overwrites the data, no fill read needed.
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        int aerr = 0;
        b = bcache_alloc_for_key(dev, lba, &aerr);
        if (!b) {
            if (aerr)
                return aerr;
            continue;                      // key appeared: retry the lookup
        }

        uint64_t dflags = spin_lock_irqsave(&b->data_lock);
        memcpy(b->data, buf, BCACHE_SECTOR);
        spin_unlock_irqrestore(&b->data_lock, dflags);

        flags = spin_lock_irqsave(&g_bcache_lock);
        b->flags &= ~BC_BUSY;
        if (!(b->flags & BC_DROPPED))
            b->flags |= BC_VALID | BC_DIRTY;
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        wait_queue_wake_all(&g_bcache_wq);
        bcache_unpin(b);
        return 0;
    }
}

// Batched multi-sector write: amortizes g_bcache_lock across contiguous
// resident non-BUSY hits while delegating misses and BUSY entries to
// bcache_write_sector() so all eviction and serialization invariants stay
// identical.
int bcache_write_sectors(struct block_device *dev, uint64_t lba,
                         uint32_t count, const void *buf)
{
    if (!g_bcache_ready)
        return -ENOMEM;
    if (dev && dev->unplugged)
        return -EIO;
    if (!dev || !dev->present)
        return -EINVAL;
    if (dev->sector_size != BCACHE_SECTOR)
        return -EINVAL;
    if (count == 0)
        return 0;
    if (!buf)
        return -EINVAL;

    const uint8_t *in = (const uint8_t *)buf;
    uint32_t pos = 0;

    while (pos < count) {
        bcache_buf_t *hits[16];
        uint32_t nhits = 0;
        uint32_t max_batch = count - pos;
        if (max_batch > 16u)
            max_batch = 16u;

        uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
        for (uint32_t k = 0; k < max_batch; k++) {
            bcache_buf_t *b = bcache_hash_lookup(dev, lba + pos + k);
            if (!b || (b->flags & BC_BUSY))
                break;
            b->refcnt++;
            bcache_lru_remove(b);
            bcache_lru_push_front(b);
            hits[nhits++] = b;
        }
        spin_unlock_irqrestore(&g_bcache_lock, flags);

        if (nhits == 0) {
            int ret = bcache_write_sector(dev, lba + pos,
                                          in + (size_t)pos * BCACHE_SECTOR);
            if (ret != 0)
                return ret;
            pos++;
            continue;
        }

        for (uint32_t k = 0; k < nhits; k++) {
            uint64_t dflags = spin_lock_irqsave(&hits[k]->data_lock);
            memcpy(hits[k]->data,
                   in + (size_t)(pos + k) * BCACHE_SECTOR,
                   BCACHE_SECTOR);
            spin_unlock_irqrestore(&hits[k]->data_lock, dflags);
        }

        int wake_any = 0;
        flags = spin_lock_irqsave(&g_bcache_lock);
        for (uint32_t k = 0; k < nhits; k++) {
            if (!(hits[k]->flags & BC_DROPPED))
                hits[k]->flags |= BC_VALID | BC_DIRTY;
            if (--hits[k]->refcnt == 0) {
                (void)bcache_maybe_reclaim_dropped_locked(hits[k]);
                wake_any = 1;
            }
        }
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        if (wake_any)
            wait_queue_wake_all(&g_bcache_wq);

        pos += nhits;
    }

    return 0;
}

// ── Flush (spec §5.5: DIRTY-key snapshot + per-key BUSY drain) ────────
int bcache_flush_device(struct block_device *dev)
{
    if (!g_bcache_ready)
        return -ENOMEM;
    if (dev && dev->unplugged)
        return -EIO;
    if (!dev)
        return -EINVAL;

    // Target array outside any lock.  Flush entries are one-shot per call;
    // a device can hold at most BCACHE_BUFS dirty keys.
    uint64_t (*targets)[2] = kmalloc(sizeof(uint64_t) * 2 * BCACHE_BUFS);
    if (!targets) {
        debug_block("bcache: flush target allocation failed\n");
        return -ENOMEM;
    }

    // Snapshot: the linearization boundary of this flush.  Pinned and
    // BUSY keys are included — they are drained below.
    uint32_t ntargets = 0;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    for (int i = 0; i < BCACHE_BUFS; i++) {
        bcache_buf_t *b = bcache_buf_at(i);
        if (b->dev == dev && (b->flags & BC_DIRTY) && ntargets < BCACHE_BUFS) {
            targets[ntargets][0] = (uint64_t)(uintptr_t)b->dev;
            targets[ntargets][1] = b->lba;
            ntargets++;
        }
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);

    // Sort snapshot LBAs ascending (Shell sort, O(1) stack) so contiguous
    // dirty sectors coalesce into multi-sector backend writes.
    for (uint32_t gap = ntargets / 2u; gap > 0u; gap /= 2u) {
        for (uint32_t i = gap; i < ntargets; i++) {
            uint64_t t0 = targets[i][0];
            uint64_t t1 = targets[i][1];
            uint32_t j = i;
            while (j >= gap && targets[j - gap][1] > t1) {
                targets[j][0] = targets[j - gap][0];
                targets[j][1] = targets[j - gap][1];
                j -= gap;
            }
            targets[j][0] = t0;
            targets[j][1] = t1;
        }
    }

    uint8_t *staging = NULL;
    int first_err = 0;
    for (uint32_t t = 0; t < ntargets; ) {
        uint64_t lba0 = targets[t][1];
        // Reserve BUSY on the head key (blocks new pins, eviction, and
        // concurrent flushes).  A vanished or clean key means writeback
        // already completed elsewhere.
        bcache_buf_t *b0 = bcache_reserve_key_busy(dev, lba0);
        if (!b0) {
            t++;
            continue;
        }
        uint64_t chk = spin_lock_irqsave(&g_bcache_lock);
        int still_dirty = (b0->flags & BC_DIRTY) != 0;
        if (!still_dirty)
            b0->flags &= ~BC_BUSY;
        spin_unlock_irqrestore(&g_bcache_lock, chk);
        if (!still_dirty) {
            wait_queue_wake_all(&g_bcache_wq);
            t++;
            continue;
        }

        // Drain in-flight pins on head key before extending.
        bcache_wait_buf_pins_released(b0);

        // Non-blockingly extend with contiguous dirty, unpinned, non-BUSY
        // followers from the sorted snapshot (deadlock-free).
        uint32_t run_len = 1u;
        chk = spin_lock_irqsave(&g_bcache_lock);
        while (t + run_len < ntargets &&
               run_len < BCACHE_WRITEBACK_MAX_SECTORS &&
               targets[t + run_len][1] == lba0 + run_len) {
            bcache_buf_t *nb = bcache_hash_lookup(dev, lba0 + run_len);
            if (!nb || !(nb->flags & BC_DIRTY) ||
                (nb->flags & BC_BUSY) || nb->refcnt != 0)
                break;
            nb->flags |= BC_BUSY;
            run_len++;
        }
        spin_unlock_irqrestore(&g_bcache_lock, chk);

        int ret;
        if (run_len == 1u) {
            ret = dev->ops->write(dev, lba0, 1u, b0->data);
        } else {
            if (!staging)
                staging = kmalloc((size_t)BCACHE_WRITEBACK_MAX_SECTORS * BCACHE_SECTOR);
            if (!staging) {
                // OOM fallback: release follower reservations and flush head alone.
                chk = spin_lock_irqsave(&g_bcache_lock);
                for (uint32_t k = 1u; k < run_len; k++) {
                    bcache_buf_t *nb = bcache_hash_lookup(dev, lba0 + k);
                    if (nb)
                        nb->flags &= ~BC_BUSY;
                }
                spin_unlock_irqrestore(&g_bcache_lock, chk);
                wait_queue_wake_all(&g_bcache_wq);
                run_len = 1u;
                ret = dev->ops->write(dev, lba0, 1u, b0->data);
            } else {
                memcpy(staging, b0->data, BCACHE_SECTOR);
                for (uint32_t k = 1u; k < run_len; k++) {
                    chk = spin_lock_irqsave(&g_bcache_lock);
                    bcache_buf_t *nb = bcache_hash_lookup(dev, lba0 + k);
                    const uint8_t *src = nb ? nb->data : NULL;
                    spin_unlock_irqrestore(&g_bcache_lock, chk);
                    if (src)
                        memcpy(staging + (size_t)k * BCACHE_SECTOR, src, BCACHE_SECTOR);
                }
                ret = dev->ops->write(dev, lba0, run_len, staging);
            }
        }

        chk = spin_lock_irqsave(&g_bcache_lock);
        b0->flags &= ~BC_BUSY;
        if (ret == 0)
            b0->flags &= ~BC_DIRTY;     // only success clears DIRTY
        (void)bcache_maybe_reclaim_dropped_locked(b0);
        for (uint32_t k = 1u; k < run_len; k++) {
            bcache_buf_t *nb = bcache_hash_lookup(dev, lba0 + k);
            if (nb) {
                nb->flags &= ~BC_BUSY;
                if (ret == 0)
                    nb->flags &= ~BC_DIRTY;
                (void)bcache_maybe_reclaim_dropped_locked(nb);
            }
        }
        spin_unlock_irqrestore(&g_bcache_lock, chk);
        wait_queue_wake_all(&g_bcache_wq);

        if (ret != 0 && !first_err)
            first_err = ret;
        t += run_len;
    }
    if (staging)
        kfree(staging);

    kfree(targets);
    return first_err;
}

void bcache_drop_device(struct block_device *dev)
{
    if (!g_bcache_ready || !dev)
        return;
    int woke = 0;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    for (int i = 0; i < BCACHE_BUCKETS; i++) {
        bcache_buf_t **pp = &g_hash[i];
        while (*pp) {
            bcache_buf_t *b = *pp;
            if (b->dev == dev) {
                b->flags &= ~(BC_DIRTY | BC_VALID);
                bcache_lru_remove(b);
                if (b->refcnt == 0 && !(b->flags & BC_BUSY)) {
                    *pp = b->hash_next;
                    b->hash_next = NULL;
                    bcache_return_slot(b);
                    woke = 1;
                    continue;
                }
                /* In-flight holder (pinned or BUSY): mark BC_DROPPED so the
                 * last releaser reclaims the slot safely without UAF. */
                b->flags |= BC_DROPPED;
                woke = 1;
            }
            pp = &b->hash_next;
        }
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    if (woke)
        wait_queue_wake_all(&g_bcache_wq);
}

// ── Test hooks ────────────────────────────────────────────────────────
#if defined(OS01_HOST_TEST) || defined(OS01_SELFTEST)

void bcache_reset_for_test(void)
{
    if (!g_bcache_ready) return;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    for (int i = 0; i < BCACHE_BUCKETS; i++)
        g_hash[i] = NULL;
    g_lru_head = g_lru_tail = NULL;
    g_free_top = 0;
    for (int i = 0; i < BCACHE_BUFS; i++) {
        bcache_buf_t *b = bcache_buf_at(i);
        b->dev = NULL;
        b->lba = 0;
        b->flags = 0;
        b->refcnt = 0;
        g_free_stack[i] = b;
    }
    g_free_top = BCACHE_BUFS;
    for (int i = 0; i < BCACHE_WAITER_SLOTS; i++) {
        g_waiter_tab[i].dev = NULL;
        g_waiter_tab[i].armed = 0;
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);
}

uint32_t bcache_debug_free_slots(void)
{
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    uint32_t n = (uint32_t)g_free_top;
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    return n;
}

void bcache_debug_stats(struct block_device *dev, bcache_test_stats_t *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    if (!g_bcache_ready || !dev) return;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    for (int i = 0; i < BCACHE_BUFS; i++) {
        bcache_buf_t *b = bcache_buf_at(i);
        if (b->dev != dev) continue;
        out->entries++;
        if (b->refcnt > 0) out->pinned++;
        if (b->flags & BC_BUSY)  out->busy++;
        if (b->flags & BC_DIRTY) out->dirty++;
    }
    for (int i = 0; i < BCACHE_WAITER_SLOTS; i++) {
        if (g_waiter_tab[i].dev == dev)
            out->waiters += g_waiter_tab[i].armed;
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);
}

int bcache_debug_pin(struct block_device *dev, uint64_t lba)
{
    if (!g_bcache_ready || !dev)
        return -EINVAL;
    uint8_t tmp[BCACHE_SECTOR];
    int ret = bcache_read_sector(dev, lba, tmp);   // fill through the real path
    if (ret != 0)
        return ret;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    bcache_buf_t *b = bcache_hash_lookup(dev, lba);
    if (!b || !(b->flags & BC_VALID)) {
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        return -ENOENT;
    }
    b->refcnt++;
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    return 0;
}

void bcache_debug_unpin(struct block_device *dev, uint64_t lba)
{
    if (!g_bcache_ready || !dev)
        return;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    bcache_buf_t *b = bcache_hash_lookup(dev, lba);
    int last = 0;
    if (b && b->refcnt > 0) {
        last = (--b->refcnt == 0);
        if (last)
            (void)bcache_maybe_reclaim_dropped_locked(b);
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    if (last)
        wait_queue_wake_all(&g_bcache_wq);
}

#endif // OS01_HOST_TEST || OS01_SELFTEST

#ifdef OS01_HOST_TEST

int bcache_test_reserve_busy(struct block_device *dev, uint64_t lba)
{
    if (!g_bcache_ready || !dev)
        return -EINVAL;
    if (dev->sector_size != BCACHE_SECTOR)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    if (bcache_hash_lookup(dev, lba)) {
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        return -EEXIST;
    }
    // Free slot only — the reservation never evicts (spec: no free slot
    // means -ENOMEM for the scripting hook).
    if (g_free_top == 0) {
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        return -ENOMEM;
    }
    bcache_buf_t *b = g_free_stack[--g_free_top];
    bcache_publish_on(b, dev, lba);
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    return 0;
}

int bcache_test_drop_key(struct block_device *dev, uint64_t lba)
{
    if (!g_bcache_ready || !dev)
        return -EINVAL;
    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    bcache_buf_t *b = bcache_hash_lookup(dev, lba);
    if (!b || (b->flags & BC_BUSY) || b->refcnt > 0) {
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        return -EINVAL;
    }
    bcache_hash_remove(b);
    bcache_lru_remove(b);
    bcache_return_slot(b);
    spin_unlock_irqrestore(&g_bcache_lock, flags);
    wait_queue_wake_all(&g_bcache_wq);
    return 0;
}

int bcache_test_complete_busy(struct block_device *dev, uint64_t lba,
                              int io_result, const void *sector)
{
    if (!g_bcache_ready || !dev)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_bcache_lock);
    bcache_buf_t *b = bcache_hash_lookup(dev, lba);
    // Ownership check: only the key's own test reservation can complete,
    // and only once (a completed entry is no longer BUSY).
    if (!b || !(b->flags & BC_BUSY) || b->dev != dev || b->lba != lba) {
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        return -EINVAL;
    }
    if (io_result == 0 && !sector) {
        spin_unlock_irqrestore(&g_bcache_lock, flags);
        return -EINVAL;
    }
    spin_unlock_irqrestore(&g_bcache_lock, flags);

    if (io_result == 0) {
        memcpy(b->data, sector, BCACHE_SECTOR);
        bcache_fill_success(b);            // real success finish
        bcache_unpin(b);                   // release the test pin
        return 0;
    }
    bcache_fill_failed(b);                 // real reclaim path
    return 0;
}

#endif // OS01_HOST_TEST
