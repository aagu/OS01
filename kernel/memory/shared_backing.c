/*
 * memory/shared_backing.c — architecture-neutral registry of shared
 * pages for inode-level MAP_SHARED (aarch64 cross-process plan).
 *
 * Identity: a file-backed object is keyed by (vfs_mount instance,
 * node->ino) — independent opens/mmaps of the same mounted inode
 * rendezvous on one object; the same inode number under a different
 * mount instance stays isolated.  Anonymous objects are created per
 * call and never enter the file table.
 *
 * Pages: each object owns a sparse two-level index (fixed bucket
 * array per object, collision chains of on-demand page nodes).  A
 * published page is fully initialized before it becomes visible —
 * a racing filler never overwrites it and never publishes a partial
 * page; the loser re-looks-up under the lock, drops its candidate
 * and borrows the winner's PA.
 *
 * Lock discipline: the registry spinlock serializes lookup, publish,
 * refcount changes and last-reference removal ONLY.  Candidate
 * allocation, page zeroing, VFS reads and all reclaim run outside
 * the lock (callers hold an object reference across any lock-drop
 * window).  The static lock uses the pmm.c unlocked initial value
 * (lock field == 1); irqsave/restore guards the shared state.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <fs/vfs.h>
#include <arch/spinlock.h>
#include <memory/memory.h>     /* Phy_To_Virt */
#include <memory/pmm.h>        /* PAGE_4K_SHIFT / PAGE_4K_SIZE */
#include <memory/slab.h>       /* kmalloc / kfree */
#include <memory/shared_backing.h>

#define SHARED_FILE_BUCKETS 64u
#define SHARED_PAGE_BUCKETS 64u

struct shared_page_node {
    uint64_t index;
    uint64_t pa;
    bool     dirty;
    struct shared_page_node *next;
};

struct shared_backing {
    uint32_t refs;
    uint32_t write_refs;
    bool     anon;
    uint64_t sync_gen;
    struct vfs_node *node;              /* file-backed: held reference */
    struct vfs_mount *mount;            /* file identity (NULL anon) */
    uint64_t ino;
    struct shared_page_node *pages[SHARED_PAGE_BUCKETS];
    struct shared_page_node *retired_pages;
    struct shared_backing *file_next;   /* file-table collision chain */
};

/* pmm.c unlocked initial value: lock field == 1. */
static spinlock_T g_shared_backing_lock = { .lock = 1L };

static struct shared_backing
    *g_shared_files[SHARED_FILE_BUCKETS];

#ifdef OS01_HOST_TEST
/* Host race-test observability: the mock backend asserts that
 * allocations, reads and reclaims never run inside the registry
 * critical section. */
static _Thread_local uint32_t t_lock_depth;
static _Thread_local uint64_t t_irq_flags;

uint32_t shared_backing_test_lock_depth(void)
{
    return t_lock_depth;
}

#define REGISTRY_LOCK()                                              \
    (t_irq_flags = spin_lock_irqsave(&g_shared_backing_lock),        \
     t_lock_depth++, (uint64_t)0)
#define REGISTRY_UNLOCK(flags)                                       \
    do {                                                             \
        (void)(flags);                                               \
        t_lock_depth--;                                              \
        spin_unlock_irqrestore(&g_shared_backing_lock, t_irq_flags); \
    } while (0)
#else
#define REGISTRY_LOCK()  spin_lock_irqsave(&g_shared_backing_lock)
#define REGISTRY_UNLOCK(flags) \
    spin_unlock_irqrestore(&g_shared_backing_lock, (flags))
#endif

static uint32_t shared_file_bucket(struct vfs_mount *mount, uint64_t ino)
{
    uint64_t h = (uint64_t)(uintptr_t)mount;
    h ^= ino + UINT64_C(0x9e3779b97f4a7c15) + (h << 6) + (h >> 2);
    return (uint32_t)(h >> 4) & (SHARED_FILE_BUCKETS - 1);
}

static uint32_t shared_page_bucket(uint64_t index)
{
    uint64_t h = index * UINT64_C(0x9e3779b97f4a7c15);
    return (uint32_t)((h >> 32) ^ h) & (SHARED_PAGE_BUCKETS - 1);
}

static struct shared_backing *file_find_locked(struct vfs_mount *mount,
                                               uint64_t ino)
{
    struct shared_backing *b =
        g_shared_files[shared_file_bucket(mount, ino)];
    for (; b; b = b->file_next)
        if (b->mount == mount && b->ino == ino)
            return b;
    return NULL;
}

static struct shared_page_node *page_find_locked(
    const struct shared_backing *backing, uint64_t index)
{
    struct shared_page_node *p =
        backing->pages[shared_page_bucket(index)];
    for (; p; p = p->next)
        if (p->index == index)
            return p;
    return NULL;
}

/* File admission (spec): VFS_FILE on a registered ext2/tmpfs/vfat
 * mount with a nonzero inode number. */
static int shared_admission(const struct vfs_node *node)
{
    if (!node)
        return -EINVAL;
    if (node->type == VFS_DIR)
        return -EISDIR;
    if (node->type != VFS_FILE)
        return -EOPNOTSUPP;
    if (!node->mount || !node->mount->fs_type ||
        !node->mount->fs_type->name)
        return -EOPNOTSUPP;
    const char *name = node->mount->fs_type->name;
    if (strcmp(name, "ext2") != 0 && strcmp(name, "tmpfs") != 0 &&
        strcmp(name, "vfat") != 0)
        return -EOPNOTSUPP;
    if (node->ino == 0)
        return -EOPNOTSUPP;
    return 0;
}

/* Caller receives refs == 1.  For a file object `node` is the held
 * reference transferred from the opener. */
static struct shared_backing *backing_new(struct vfs_node *node)
{
    struct shared_backing *b = kmalloc(sizeof(*b));
    if (!b)
        return NULL;
    memset(b, 0, sizeof(*b));
    b->refs = 1;
    b->anon = (node == NULL);
    b->node = node;
    if (node) {
        b->mount = node->mount;
        b->ino = node->ino;
    }
    return b;
}

/* Runs with no registry lock held: flushes any remaining dirty pages,
 * frees every published and retired page, the object metadata and the
 * held node reference. */
static void backing_destroy(struct shared_backing *backing)
{
    for (uint32_t i = 0; i < SHARED_PAGE_BUCKETS; i++) {
        struct shared_page_node *p = backing->pages[i];
        while (p) {
            struct shared_page_node *next = p->next;
            if (p->dirty && !backing->anon && backing->node &&
                p->index <= (UINT64_MAX >> PAGE_4K_SHIFT)) {
                uint64_t off = p->index << PAGE_4K_SHIFT;
                uint64_t file_size = backing->node->size;
                if (off < file_size) {
                    uint64_t avail = file_size - off;
                    uint64_t len = avail < PAGE_4K_SIZE ? avail : PAGE_4K_SIZE;
                    (void)vfs_write(backing->node, off, len,
                                    Phy_To_Virt(p->pa));
                }
            }
            free_4k_page(p->pa);
            kfree(p);
            p = next;
        }
    }
    struct shared_page_node *rp = backing->retired_pages;
    while (rp) {
        struct shared_page_node *next = rp->next;
        free_4k_page(rp->pa);
        kfree(rp);
        rp = next;
    }
    struct vfs_node *node = backing->node;
    kfree(backing);
    if (node)
        vfs_node_put(node);
}

int shared_backing_open_file(struct vfs_node *node,
                             struct shared_backing **out)
{
    if (!out)
        return -EINVAL;
    int adm = shared_admission(node);
    if (adm != 0)
        return adm;

    /* Hold our node reference before the identity can be published so
     * the object keeps the inode alive across any lock-drop window. */
    struct vfs_node *held = vfs_node_get(node);

    uint64_t flags = REGISTRY_LOCK();
    struct shared_backing *found =
        file_find_locked(node->mount, node->ino);
    if (found) {
        found->refs++;
        REGISTRY_UNLOCK(flags);
        vfs_node_put(held);
        *out = found;
        return 0;
    }
    REGISTRY_UNLOCK(flags);

    struct shared_backing *cand = backing_new(node);
    if (!cand) {
        vfs_node_put(held);
        return -ENOMEM;
    }

    flags = REGISTRY_LOCK();
    found = file_find_locked(node->mount, node->ino);
    if (found) {
        found->refs++;
        REGISTRY_UNLOCK(flags);
        /* Concurrent opener won the publish: the candidate never
         * entered the table (empty page set) — return its node
         * reference and hand out the winner. */
        kfree(cand);
        vfs_node_put(held);
        *out = found;
        return 0;
    }
    uint32_t bucket = shared_file_bucket(node->mount, node->ino);
    cand->file_next = g_shared_files[bucket];
    g_shared_files[bucket] = cand;
    REGISTRY_UNLOCK(flags);

    *out = cand;
    return 0;
}

int shared_backing_create_anon(struct shared_backing **out)
{
    if (!out)
        return -EINVAL;
    struct shared_backing *b = backing_new(NULL);
    if (!b)
        return -ENOMEM;
    *out = b;
    return 0;
}

void shared_backing_get(struct shared_backing *backing)
{
    if (!backing)
        return;
    uint64_t flags = REGISTRY_LOCK();
    backing->refs++;
    REGISTRY_UNLOCK(flags);
}

void shared_backing_put(struct shared_backing *backing)
{
    if (!backing)
        return;
    /* One reference per holder (VMA fragment, mmap transient, open_file
     * winner — see shared_backing.h).  While the object is alive a
     * refs==0 put is a no-op; a put after backing_destroy() freed the
     * object is unreachable under that contract and pinned by the host
     * suite's double_frees == 0 baseline. */
    bool destroy = false;

    uint64_t flags = REGISTRY_LOCK();
    if (backing->refs > 0 && --backing->refs == 0) {
        if (!backing->anon) {
            struct shared_backing **pp =
                &g_shared_files[shared_file_bucket(backing->mount,
                                                   backing->ino)];
            while (*pp && *pp != backing)
                pp = &(*pp)->file_next;
            if (*pp)
                *pp = backing->file_next;
        }
        destroy = true;
    }
    REGISTRY_UNLOCK(flags);

    if (destroy)
        backing_destroy(backing);
}

void shared_backing_write_get(struct shared_backing *backing)
{
    if (!backing)
        return;
    uint64_t flags = REGISTRY_LOCK();
    backing->write_refs++;
    REGISTRY_UNLOCK(flags);
}

void shared_backing_write_put(struct shared_backing *backing)
{
    if (!backing)
        return;
    uint64_t flags = REGISTRY_LOCK();
    if (backing->write_refs > 0)
        backing->write_refs--;
    REGISTRY_UNLOCK(flags);
}

uint32_t shared_backing_writable_count(struct vfs_node *node)
{
    if (!node || !node->mount || node->ino == 0)
        return 0;
    uint64_t flags = REGISTRY_LOCK();
    struct shared_backing *found = file_find_locked(node->mount, node->ino);
    uint32_t n = found ? found->write_refs : 0;
    REGISTRY_UNLOCK(flags);
    return n;
}

static int backing_get_page(struct shared_backing *backing, uint64_t index,
                            uint64_t *pa_out, bool allow_file_io)
{
    if (!backing || !pa_out)
        return -EINVAL;

    uint64_t flags = REGISTRY_LOCK();
    struct shared_page_node *hit = page_find_locked(backing, index);
    uint64_t pa = hit ? hit->pa : 0;
    REGISTRY_UNLOCK(flags);
    if (hit) {
        *pa_out = pa;
        return 0;
    }

    if (!allow_file_io && !backing->anon)
        return -EFAULT;

    int ret = 0;
    uint64_t cand_pa = 0;
    struct shared_page_node *entry = NULL;

    if (!backing->anon &&
        index > (UINT64_MAX >> PAGE_4K_SHIFT)) {
        /* index << PAGE_4K_SHIFT would not be a lossless byte
         * offset. */
        ret = -EINVAL;
        goto recheck;
    }

    /* Candidate preparation outside the registry lock: the caller
     * holds an object reference, so the object cannot disappear. */
    cand_pa = alloc_4k_page();
    if (!cand_pa) {
        ret = -ENOMEM;
        goto recheck;
    }
    entry = kmalloc(sizeof(*entry));
    if (!entry) {
        ret = -ENOMEM;
        goto recheck_free_pa;
    }

    /* Initialize the whole page first: short reads, holes and EOF
     * leave the zeroed tail (anonymous fills stay all-zero). */
    memset((void *)Phy_To_Virt(cand_pa), 0, PAGE_4K_SIZE);

    if (!backing->anon) {
        int n = vfs_read(backing->node, index << PAGE_4K_SHIFT,
                         PAGE_4K_SIZE, Phy_To_Virt(cand_pa));
        if (n < 0) {
            ret = (n == -ENOMEM) ? -ENOMEM : -EFAULT;
            goto recheck_free_both;
        }
    }

    /* Second lookup under the lock: only one fully-prepared candidate
     * per key gets published; a concurrent winner keeps its page. */
    flags = REGISTRY_LOCK();
    hit = page_find_locked(backing, index);
    if (hit) {
        pa = hit->pa;
        REGISTRY_UNLOCK(flags);
        free_4k_page(cand_pa);
        kfree(entry);
        *pa_out = pa;
        return 0;
    }
    entry->index = index;
    entry->pa = cand_pa;
    uint32_t bucket = shared_page_bucket(index);
    entry->next = backing->pages[bucket];
    backing->pages[bucket] = entry;
    REGISTRY_UNLOCK(flags);

    *pa_out = cand_pa;
    return 0;

recheck_free_both:
    free_4k_page(cand_pa);
    kfree(entry);
    goto recheck;
recheck_free_pa:
    free_4k_page(cand_pa);
    goto recheck;
recheck:
    /* Error path: an already-published page still wins so a racing
     * caller gets a valid PA instead of an error. */
    flags = REGISTRY_LOCK();
    hit = page_find_locked(backing, index);
    pa = hit ? hit->pa : 0;
    REGISTRY_UNLOCK(flags);
    if (hit) {
        *pa_out = pa;
        return 0;
    }
    return ret;
}

int shared_backing_page(struct shared_backing *backing, uint64_t index,
                        uint64_t *pa_out)
{
    return backing_get_page(backing, index, pa_out, true);
}

int shared_backing_page_noio(struct shared_backing *backing, uint64_t index,
                             uint64_t *pa_out)
{
    return backing_get_page(backing, index, pa_out, false);
}

__attribute__((weak)) bool arch_shared_backing_invalidate(
    struct shared_backing *backing, uint64_t first_dead_index)
{
    (void)backing;
    (void)first_dead_index;
    return true;
}

void shared_backing_mark_dirty(struct shared_backing *backing, uint64_t index)
{
    if (!backing || backing->anon)
        return;
    uint64_t flags = REGISTRY_LOCK();
    struct shared_page_node *hit = page_find_locked(backing, index);
    if (hit)
        hit->dirty = true;
    REGISTRY_UNLOCK(flags);
}

bool shared_backing_confirm_page(struct shared_backing *backing,
                                 uint64_t index, uint64_t pa, bool mark_dirty)
{
    if (!backing || pa == 0)
        return false;
    uint64_t flags = REGISTRY_LOCK();
    struct shared_page_node *hit = page_find_locked(backing, index);
    bool ok = (hit != NULL && hit->pa == pa);
    if (ok && mark_dirty && !backing->anon)
        hit->dirty = true;
    REGISTRY_UNLOCK(flags);
    return ok;
}

/* Preserve ascending write order without scanning every bucket for each
 * page in a contiguous dirty run. Sparse ranges still skip holes. */
static struct shared_page_node *next_dirty_page_locked(
    struct shared_backing *backing, uint64_t cursor, uint64_t end_index)
{
    if (cursor >= end_index)
        return NULL;
    struct shared_page_node *page = page_find_locked(backing, cursor);
    if (page && page->dirty)
        return page;

    struct shared_page_node *best = NULL;
    for (uint32_t i = 0; i < SHARED_PAGE_BUCKETS; i++) {
        for (struct shared_page_node *p = backing->pages[i]; p; p = p->next) {
            if (!p->dirty || p->index < cursor || p->index >= end_index)
                continue;
            if (!best || p->index < best->index)
                best = p;
        }
    }
    return best;
}

int shared_backing_writeback_range(struct shared_backing *backing,
                                   uint64_t start_index,
                                   uint64_t end_index)
{
    if (!backing || backing->anon || !backing->node ||
        start_index >= end_index)
        return 0;

    uint8_t *bounce = kmalloc(PAGE_4K_SIZE);
    if (!bounce)
        return -ENOMEM;

    int first_err = 0;
    uint64_t cursor = start_index;

    for (;;) {
        uint64_t flags = REGISTRY_LOCK();
        struct shared_page_node *best = next_dirty_page_locked(backing, cursor, end_index);
        if (!best) {
            REGISTRY_UNLOCK(flags);
            break;
        }
        uint64_t idx = best->index;
        best->dirty = false;
        memcpy(bounce, (const void *)Phy_To_Virt(best->pa), PAGE_4K_SIZE);
        REGISTRY_UNLOCK(flags);

        if (idx <= (UINT64_MAX >> PAGE_4K_SHIFT)) {
            uint64_t off = idx << PAGE_4K_SHIFT;
            uint64_t file_size = backing->node->size;
            if (off < file_size) {
                uint64_t avail = file_size - off;
                uint64_t len = avail < PAGE_4K_SIZE ? avail : PAGE_4K_SIZE;
                int n = vfs_write(backing->node, off, len, bounce);
                if (n < 0 || (uint64_t)n < len) {
                    flags = REGISTRY_LOCK();
                    struct shared_page_node *hit = page_find_locked(backing, idx);
                    if (hit)
                        hit->dirty = true;
                    REGISTRY_UNLOCK(flags);
                    if (first_err == 0)
                        first_err = (n == -ENOMEM) ? -ENOMEM : -EIO;
                }
            }
        }

        if (idx == UINT64_MAX)
            break;
        cursor = idx + 1;
    }

    kfree(bounce);
    return first_err;
}

int shared_backing_writeback_all(struct shared_backing *backing)
{
    return shared_backing_writeback_range(backing, 0, UINT64_MAX);
}

int shared_backing_sync_file(struct vfs_node *node)
{
    if (!node || !node->mount || node->ino == 0)
        return 0;

    uint64_t flags = REGISTRY_LOCK();
    struct shared_backing *b = file_find_locked(node->mount, node->ino);
    if (b)
        b->refs++;
    REGISTRY_UNLOCK(flags);

    if (!b)
        return 0;

    int rc = shared_backing_writeback_all(b);
    shared_backing_put(b);
    return rc;
}

int shared_backing_sync_all(void)
{
    static uint64_t g_sync_gen = 0;
    uint64_t gen;

    uint64_t flags = REGISTRY_LOCK();
    gen = ++g_sync_gen;
    if (gen == 0)
        gen = ++g_sync_gen;
    REGISTRY_UNLOCK(flags);

    int first_err = 0;
    for (;;) {
        struct shared_backing *batch[16];
        size_t count = 0;

        flags = REGISTRY_LOCK();
        for (uint32_t i = 0; i < SHARED_FILE_BUCKETS && count < 16; i++) {
            for (struct shared_backing *b = g_shared_files[i]; b;
                 b = b->file_next) {
                if (b->sync_gen != gen) {
                    b->sync_gen = gen;
                    b->refs++;
                    batch[count++] = b;
                    if (count == 16)
                        break;
                }
            }
        }
        REGISTRY_UNLOCK(flags);

        if (count == 0)
            break;

        for (size_t i = 0; i < count; i++) {
            int rc = shared_backing_writeback_all(batch[i]);
            if (rc != 0 && first_err == 0)
                first_err = rc;
            shared_backing_put(batch[i]);
        }
    }
    return first_err;
}

void shared_backing_read_overlay(struct vfs_node *node, uint64_t offset,
                                 uint64_t size, void *buf)
{
    if (!node || !node->mount || node->ino == 0 || !buf || size == 0)
        return;
    if (offset > UINT64_MAX - size)
        return;

    uint64_t flags = REGISTRY_LOCK();
    struct shared_backing *b = file_find_locked(node->mount, node->ino);
    if (b) {
        uint64_t cur = offset;
        uint64_t end = offset + size;
        while (cur < end) {
            uint64_t idx = cur >> PAGE_4K_SHIFT;
            uint64_t page_off = cur & (PAGE_4K_SIZE - 1);
            uint64_t chunk = PAGE_4K_SIZE - page_off;
            if (chunk > end - cur)
                chunk = end - cur;
            struct shared_page_node *hit = page_find_locked(b, idx);
            if (hit) {
                memcpy((uint8_t *)buf + (cur - offset),
                       (const uint8_t *)Phy_To_Virt(hit->pa) + page_off,
                       chunk);
            }
            cur += chunk;
        }
    }
    REGISTRY_UNLOCK(flags);
}

void shared_backing_write_overlay(struct vfs_node *node, uint64_t offset,
                                  uint64_t size, const void *buf)
{
    if (!node || !node->mount || node->ino == 0 || !buf || size == 0)
        return;
    if (offset > UINT64_MAX - size)
        return;

    uint64_t flags = REGISTRY_LOCK();
    struct shared_backing *b = file_find_locked(node->mount, node->ino);
    if (b) {
        uint64_t cur = offset;
        uint64_t end = offset + size;
        while (cur < end) {
            uint64_t idx = cur >> PAGE_4K_SHIFT;
            uint64_t page_off = cur & (PAGE_4K_SIZE - 1);
            uint64_t chunk = PAGE_4K_SIZE - page_off;
            if (chunk > end - cur)
                chunk = end - cur;
            struct shared_page_node *hit = page_find_locked(b, idx);
            if (hit) {
                memcpy((uint8_t *)Phy_To_Virt(hit->pa) + page_off,
                       (const uint8_t *)buf + (cur - offset),
                       chunk);
            }
            cur += chunk;
        }
    }
    REGISTRY_UNLOCK(flags);
}

void shared_backing_truncate(struct vfs_node *node, uint64_t new_size)
{
    if (!node || !node->mount || node->ino == 0)
        return;

    uint64_t first_dead = (new_size > UINT64_MAX - (PAGE_4K_SIZE - 1))
                              ? ((UINT64_MAX >> PAGE_4K_SHIFT) + 1)
                              : ((new_size + PAGE_4K_SIZE - 1) >> PAGE_4K_SHIFT);

    uint64_t flags = REGISTRY_LOCK();
    struct shared_backing *b = file_find_locked(node->mount, node->ino);
    if (!b) {
        REGISTRY_UNLOCK(flags);
        return;
    }
    b->refs++;

    if ((new_size & (PAGE_4K_SIZE - 1)) != 0) {
        uint64_t tail_idx = new_size >> PAGE_4K_SHIFT;
        uint64_t tail_off = new_size & (PAGE_4K_SIZE - 1);
        struct shared_page_node *tail = page_find_locked(b, tail_idx);
        if (tail) {
            memset((uint8_t *)Phy_To_Virt(tail->pa) + tail_off, 0,
                   PAGE_4K_SIZE - tail_off);
        }
    }

    struct shared_page_node *dead = NULL;
    for (uint32_t i = 0; i < SHARED_PAGE_BUCKETS; i++) {
        struct shared_page_node **pp = &b->pages[i];
        while (*pp) {
            struct shared_page_node *p = *pp;
            if (p->index >= first_dead) {
                *pp = p->next;
                p->next = dead;
                dead = p;
            } else {
                pp = &p->next;
            }
        }
    }
    REGISTRY_UNLOCK(flags);

    if (dead) {
        bool all_unmapped = arch_shared_backing_invalidate(b, first_dead);
        if (all_unmapped) {
            while (dead) {
                struct shared_page_node *next = dead->next;
                free_4k_page(dead->pa);
                kfree(dead);
                dead = next;
            }
        } else {
            flags = REGISTRY_LOCK();
            while (dead) {
                struct shared_page_node *next = dead->next;
                dead->next = b->retired_pages;
                b->retired_pages = dead;
                dead = next;
            }
            REGISTRY_UNLOCK(flags);
        }
    }

    shared_backing_put(b);
}
