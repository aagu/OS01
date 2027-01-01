// kernel/block/blockdev.c — dynamic block device registry (ARCH-10)
//
// The registry is a linked list of individually allocated objects.  Every
// registration allocates its own object, so the number of block devices is
// bounded by memory instead of by a compile-time table size.
//
// Two invariants drive the layout:
//
//   * A published object never moves.  AHCI, GPT, devfs and the boot path
//     hold block_device_t pointers for the lifetime of the system, so the
//     registry must not be a reallocatable array.
//   * Allocation and driver/VFS callbacks happen outside the registry
//     lock.  Only the duplicate-name re-check and the publish run inside
//     the short irqsave critical section.
//
// The list node lives in a private wrapper, so the published struct
// block_device keeps the shape the ARCH-9 consumers already know.

#include <block/blockdev.h>
#include <block/bcache.h>
#include <fs/procfs_fmt.h>
#include <core/debug.h>
#include <errno.h>
#include <kernel.h>          // container_of
#include <list.h>
#include <memory/slab.h>     // kmalloc, kfree
#include <stdbool.h>
#include <string.h>
#include <arch/spinlock.h>

#include <sync/mutex.h>

struct gpt_info;

/* Optional hooks resolved in full kernel builds; NULL in standalone
 * block/bcache hosttests that do not link devfs.c / vfs.c / gpt.c. */
extern int devfs_unregister(const char *name) __attribute__((weak));
extern void vfs_ns_lock(void) __attribute__((weak));
extern void vfs_ns_unlock(void) __attribute__((weak));
extern bool vfs_bdev_tree_is_mounted_locked(const block_device_t *disk) __attribute__((weak));
extern struct gpt_info *gpt_scan(block_device_t *disk) __attribute__((weak));

// ── Registry ───────────────────────────────────────────────────────
//
// Private wrapper: the published object is embedded in it, so one
// allocation owns both the registry linkage and the object.  The
// wrapper is never moved or reallocated, so &entry->dev is a stable
// address for the whole lifetime of the device.
struct block_device_entry {
    list_t         node;  /* registry linkage (private) */
    block_device_t dev;   /* the published object */
};

// Head sentinels.  g_registry holds the enumerable devices in
// registration order (g_registry.next is the first, g_registry.prev the
// last one); g_retired holds the devices that were rolled back during
// boot.  Both are statically initialized, so block_device_init() never
// has to reset (and thereby lose) the registry.
static list_t     g_registry = { &g_registry, &g_registry };
static list_t     g_retired  = { &g_retired,  &g_retired  };
static spinlock_T g_registry_lock = SPINLOCK_INIT;
static int        g_registry_ready = 0;
static mutex_t    g_blk_reread_lock;
static uint32_t   g_blk_reread_lock_state = 0; /* 0=uninit, 1=initing, 2=ready */

static void ensure_blk_reread_lock(void)
{
    if (__atomic_load_n(&g_blk_reread_lock_state, __ATOMIC_ACQUIRE) == 2u)
        return;
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&g_blk_reread_lock_state, &expected, 1u, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        mutex_init(&g_blk_reread_lock);
        __atomic_store_n(&g_blk_reread_lock_state, 2u, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_blk_reread_lock_state, __ATOMIC_ACQUIRE) != 2u) {
            /* spin until one-time init completes */
        }
    }
}

// ── Internal helpers (caller holds g_registry_lock) ────────────────

// Membership test by pointer identity.  The candidate pointer is only
// compared, never dereferenced, so a foreign pointer is safe to pass.
static struct block_device_entry *registry_find(block_device_t *dev)
{
    for (list_t *n = list_next(&g_registry); n && n != &g_registry; n = list_next(n)) {
        struct block_device_entry *e = container_of(n, struct block_device_entry, node);
        if (&e->dev == dev)
            return e;
    }
    return NULL;
}

static bool registry_name_taken(const char *name)
{
    for (list_t *n = list_next(&g_registry); n && n != &g_registry; n = list_next(n)) {
        struct block_device_entry *e = container_of(n, struct block_device_entry, node);
        if (strcmp(e->dev.name, name) == 0)
            return true;
    }
    return false;
}

// ── Initialization ─────────────────────────────────────────────────

// Idempotent.  The registry is statically initialized, so there is
// nothing to set up here and nothing that could reset (and leak) the
// objects published by an earlier call.
void block_device_init(void)
{
    ensure_blk_reread_lock();
    if (g_registry_ready)
        return;

    // ARCH-6: the cache pools must exist before the first device is
    // published.  A failed cache init leaves the registry not-ready so a
    // later register retries it.
    if (bcache_init() != 0)
        return;

    g_registry_ready = 1;
    debug_block("block: subsystem initialized\n");
}

// ── Registration ──────────────────────────────────────────────────

int block_device_register(const struct block_device_desc *desc, block_device_t **out)
{
    if (out)
        *out = NULL;

    if (!desc || !desc->name || desc->name[0] == '\0')
        return -EINVAL;

    if (strlen(desc->name) >= BLOCKDEV_NAME_MAX)
        return -EINVAL;

    // read op is required; write and flush are optional
    if (!desc->ops || !desc->ops->read)
        return -EINVAL;

    // ARCH-6: cache pools must exist before a device publishes.  Retried
    // on every register when a previous init failed.
    if (bcache_init() != 0) {
        debug_block("block: cache init failed, cannot register %s\n", desc->name);
        return -ENOMEM;
    }

    // Allocate and initialize outside the registry lock: the object is
    // published only after the duplicate-name re-check below.
    struct block_device_entry *entry = kmalloc(sizeof(*entry));
    if (!entry) {
        debug_block("block: allocation failed for %s\n", desc->name);
        return -ENOMEM;
    }

    memset(&entry->dev, 0, sizeof(entry->dev));
    strncpy(entry->dev.name, desc->name, BLOCKDEV_NAME_MAX - 1);
    entry->dev.sector_count = desc->sector_count;
    entry->dev.sector_size  = desc->sector_size ? desc->sector_size : 512;
    entry->dev.present      = 1;
    entry->dev.kind         = desc->kind;
    entry->dev.ops          = desc->ops;
    entry->dev.private_data = desc->private_data;
    entry->dev.parent       = desc->parent;
    entry->dev.last_error   = 0;
    entry->dev.boot_source_id = desc->boot_source_id;
    entry->dev.read_only    = desc->read_only
                            || (desc->parent && desc->parent->read_only);
    list_init(&entry->node);

    // Publish: re-check the duplicate name against the live registry and
    // append at the tail, so the enumeration order follows the
    // successful registration order.  A device registered after a boot
    // unregister therefore lands at the end, not in the hole the
    // unregistered device left behind.
    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    if (registry_name_taken(desc->name)) {
        spin_unlock_irqrestore(&g_registry_lock, flags);
        kfree(entry);
        debug_block("block: duplicate name %s\n", desc->name);
        return -EEXIST;
    }
    list_add_to_before(&g_registry, &entry->node);   // append at the tail
    spin_unlock_irqrestore(&g_registry_lock, flags);

    if (out)
        *out = &entry->dev;

    debug_block("block: registered %s (%lu sectors, %lu MB, kind=%d)\n",
                entry->dev.name, entry->dev.sector_count,
                entry->dev.sector_count * entry->dev.sector_size / 1024 / 1024,
                entry->dev.kind);
    return 0;
}

int block_alloc_disk_name(const char *prefix, char *out_name, size_t max_len)
{
    if (!prefix || !out_name || max_len == 0)
        return -EINVAL;

    size_t plen = strlen(prefix);
    if (plen == 0 || plen + 2 > max_len || plen + 2 > BLOCKDEV_NAME_MAX)
        return -ENOSPC;

    char candidate[BLOCKDEV_NAME_MAX];
    memcpy(candidate, prefix, plen);
    candidate[plen + 1] = '\0';

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    for (char c = 'a'; c <= 'z'; c++) {
        candidate[plen] = c;
        if (!registry_name_taken(candidate)) {
            spin_unlock_irqrestore(&g_registry_lock, flags);
            memcpy(out_name, candidate, plen + 2);
            return 0;
        }
    }
    spin_unlock_irqrestore(&g_registry_lock, flags);
    return -ENOSPC;
}

// ── Boot unregistration ───────────────────────────────────────────

int block_device_unregister_boot(block_device_t *dev)
{
    if (!dev)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);

    // Membership is decided by registry identity, not by an address
    // range: a pointer that is not a member returns -EINVAL and is
    // never dereferenced.
    struct block_device_entry *entry = registry_find(dev);
    if (!entry) {
        spin_unlock_irqrestore(&g_registry_lock, flags);
        return -EINVAL;
    }

    // A disk that still has registered partition children cannot be
    // rolled back — the children have to go first.
    for (list_t *n = list_next(&g_registry); n && n != &g_registry; n = list_next(n)) {
        struct block_device_entry *child = container_of(n, struct block_device_entry, node);
        if (child->dev.parent == dev) {
            spin_unlock_irqrestore(&g_registry_lock, flags);
            debug_block("block: %s still has the partition %s\n",
                        entry->dev.name, child->dev.name);
            return -EBUSY;
        }
    }

    // Release the device from the enumerable registry.  The object
    // itself is retired, not freed: consumers (devfs, GPT, the AHCI
    // port) may still hold the pointer, and the documented behaviour
    // of an unregistered device is "reads fail with -EINVAL" — which
    // needs the object to stay readable.  A retired object keeps its
    // address, so no other object moves either.
    list_del(&entry->node);
    list_add_to_before(&g_retired, &entry->node);
    entry->dev.present = 0;
    entry->dev.ops = NULL;
    entry->dev.private_data = NULL;

    char name[BLOCKDEV_NAME_MAX];
    strncpy(name, entry->dev.name, sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';

    spin_unlock_irqrestore(&g_registry_lock, flags);

    // ARCH-6: silent drop of this device's cache entries (no writeback —
    // the ops are retired).  Only reached for a successfully retired,
    // quiescent device; a foreign/EBUSY rejection returns earlier.
    bcache_drop_device(dev);

    debug_block("block: unregistering %s\n", name);
    return 0;
}

// ── Runtime hot-unplug unregistration (USBHP-3) ───────────────────

struct block_unreg_item {
    block_device_t *dev;
    void (*release)(block_device_t *dev);
    char name[BLOCKDEV_NAME_MAX];
};

#define BLOCKDEV_UNREG_BATCH 8

static void block_retire_one_locked(struct block_device_entry *entry,
                                    struct block_unreg_item *out)
{
    list_del(&entry->node);
    list_add_to_before(&g_retired, &entry->node);
    entry->dev.present = 0;
    entry->dev.unplugged = 1;
    entry->dev.last_error = -EIO;

    out->dev = &entry->dev;
    out->release = NULL;
    strncpy(out->name, entry->dev.name, sizeof(out->name) - 1);
    out->name[sizeof(out->name) - 1] = '\0';

    if (entry->dev.active_io == 0 && !entry->dev.released) {
        entry->dev.released = 1;
        out->release = entry->dev.ops ? entry->dev.ops->release : NULL;
        entry->dev.ops = NULL;
    }
}

int block_device_unregister(block_device_t *dev)
{
    if (!dev)
        return -EINVAL;

    bool parent_retired = false;
    struct block_unreg_item parent_item;
    memset(&parent_item, 0, sizeof(parent_item));

    for (;;) {
        struct block_unreg_item batch[BLOCKDEV_UNREG_BATCH];
        int count = 0;
        bool more_children = false;

        uint64_t flags = spin_lock_irqsave(&g_registry_lock);
        struct block_device_entry *entry = registry_find(dev);
        if (!entry) {
            spin_unlock_irqrestore(&g_registry_lock, flags);
            return parent_retired ? 0 : -EINVAL;
        }

        /* Collect and retire partition children first. */
        list_t *n = list_next(&g_registry);
        while (n && n != &g_registry) {
            list_t *next = list_next(n);
            struct block_device_entry *child = container_of(n, struct block_device_entry, node);
            if (child->dev.parent == dev) {
                if (count < BLOCKDEV_UNREG_BATCH) {
                    block_retire_one_locked(child, &batch[count++]);
                } else {
                    more_children = true;
                    break;
                }
            }
            n = next;
        }

        if (!more_children) {
            block_retire_one_locked(entry, &parent_item);
            parent_retired = true;
        }
        spin_unlock_irqrestore(&g_registry_lock, flags);

        /* Outside g_registry_lock: remove child /dev nodes and release drained children. */
        for (int i = 0; i < count; i++) {
            if (devfs_unregister && batch[i].name[0])
                (void)devfs_unregister(batch[i].name);
            if (batch[i].release)
                batch[i].release(batch[i].dev);
        }

        if (parent_retired)
            break;
    }

    /* Outside g_registry_lock: remove parent /dev node, drop dirty/cached bcache
     * entries without writeback, and invoke parent release if active_io == 0. */
    if (devfs_unregister && parent_item.name[0])
        (void)devfs_unregister(parent_item.name);

    if (dev->parent == NULL)
        bcache_drop_device(dev);

    if (parent_item.release)
        parent_item.release(parent_item.dev);

    debug_block("block: runtime unregistered %s\n", parent_item.name);
    return 0;
}

bool block_disk_has_partitions(const block_device_t *disk)
{
    if (!disk)
        return false;

    bool found = false;
    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    for (list_t *n = list_next(&g_registry); n && n != &g_registry; n = list_next(n)) {
        struct block_device_entry *e = container_of(n, struct block_device_entry, node);
        if (e->dev.parent == disk && e->dev.kind == BLOCK_PARTITION && e->dev.present) {
            found = true;
            break;
        }
    }
    spin_unlock_irqrestore(&g_registry_lock, flags);
    return found;
}

static void block_device_unregister_partitions(block_device_t *disk)
{
    if (!disk)
        return;

    for (;;) {
        struct block_unreg_item batch[BLOCKDEV_UNREG_BATCH];
        int count = 0;
        bool more_children = false;

        uint64_t flags = spin_lock_irqsave(&g_registry_lock);
        list_t *n = list_next(&g_registry);
        while (n && n != &g_registry) {
            list_t *next = list_next(n);
            struct block_device_entry *child = container_of(n, struct block_device_entry, node);
            if (child->dev.parent == disk && child->dev.kind == BLOCK_PARTITION) {
                if (count < BLOCKDEV_UNREG_BATCH) {
                    block_retire_one_locked(child, &batch[count++]);
                } else {
                    more_children = true;
                    break;
                }
            }
            n = next;
        }
        spin_unlock_irqrestore(&g_registry_lock, flags);

        for (int i = 0; i < count; i++) {
            if (devfs_unregister && batch[i].name[0])
                (void)devfs_unregister(batch[i].name);
            if (batch[i].release)
                batch[i].release(batch[i].dev);
        }

        if (!more_children)
            break;
    }
}

int block_device_reread_partitions(block_device_t *disk)
{
    if (!disk || disk->kind != BLOCK_DISK)
        return -EINVAL;
    if (disk->unplugged)
        return -EIO;
    if (!disk->present)
        return -ENODEV;

    ensure_blk_reread_lock();
    mutex_lock(&g_blk_reread_lock);
    if (vfs_ns_lock)
        vfs_ns_lock();

    int rc = 0;
    if (disk->unplugged) {
        rc = -EIO;
        goto out;
    }
    if (!disk->present) {
        rc = -ENODEV;
        goto out;
    }

    if (vfs_bdev_tree_is_mounted_locked && vfs_bdev_tree_is_mounted_locked(disk)) {
        rc = -EBUSY;
        goto out;
    }

    rc = block_device_flush(disk);
    if (rc != 0)
        goto out;

    block_device_unregister_partitions(disk);
    bcache_drop_device(disk);

    if (disk->unplugged) {
        rc = -EIO;
        goto out;
    }
    if (!disk->present) {
        rc = -ENODEV;
        goto out;
    }

    if (gpt_scan) {
        struct gpt_info *gpt = gpt_scan(disk);
        if (gpt)
            kfree(gpt);
    }

out:
    if (vfs_ns_unlock)
        vfs_ns_unlock();
    mutex_unlock(&g_blk_reread_lock);
    return rc;
}

// ── In-flight I/O tracking ────────────────────────────────────────

static int block_io_enter(block_device_t *dev, const struct block_device_ops **out_ops)
{
    if (!dev)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    if (dev->unplugged) {
        spin_unlock_irqrestore(&g_registry_lock, flags);
        return -EIO;
    }
    if (!dev->present) {
        spin_unlock_irqrestore(&g_registry_lock, flags);
        return -EINVAL;
    }
    const struct block_device_ops *ops = dev->ops;
    dev->active_io++;
    spin_unlock_irqrestore(&g_registry_lock, flags);

    *out_ops = ops;
    return 0;
}

static void block_io_leave(block_device_t *dev)
{
    void (*rel)(block_device_t *) = NULL;
    bool drop_cache = false;

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    if (dev->active_io > 0)
        dev->active_io--;
    if (dev->unplugged && dev->active_io == 0 && !dev->released) {
        dev->released = 1;
        rel = dev->ops ? dev->ops->release : NULL;
        dev->ops = NULL;
        drop_cache = (dev->parent == NULL);
    }
    spin_unlock_irqrestore(&g_registry_lock, flags);

    if (drop_cache)
        bcache_drop_device(dev);
    if (rel)
        rel(dev);
}

// ── Mark device error ─────────────────────────────────────────────
void block_device_mark_failed(block_device_t *dev, int error)
{
    if (!dev)
        return;
    dev->last_error = error;
}

// ── Read ──────────────────────────────────────────────────────────
int block_device_read(block_device_t *dev, uint64_t lba,
                      uint32_t count, void *buffer)
{
    const struct block_device_ops *ops = NULL;
    int erc = block_io_enter(dev, &ops);
    if (erc != 0) {
        debug_block("block: read on invalid/unplugged device (%d)\n", erc);
        return erc;
    }

    int ret = -EINVAL;
    if (count > 0 && !buffer)
        goto out;
    if (lba + count < lba)
        goto out;
    if (count == 0) {
        ret = (lba <= dev->sector_count) ? 0 : -EINVAL;
        goto out;
    }
    if (lba + count > dev->sector_count) {
        debug_block("block: read past end of device\n");
        goto out;
    }
    if (!ops || !ops->read)
        goto out;

    // ARCH-6: physical disks go through the sector cache; partitions
    // forward through their ops to the parent's wrapper (which caches
    // under the disk key), so physical blocks have exactly one key.
    if (dev->parent == NULL) {
        ret = bcache_read_sectors(dev, lba, count, buffer);
    } else {
        ret = ops->read(dev, lba, count, buffer);
    }
    if (ret != 0)
        dev->last_error = ret;

out:
    block_io_leave(dev);
    return ret;
}

// ── Write ─────────────────────────────────────────────────────────
int block_device_write(block_device_t *dev, uint64_t lba,
                       uint32_t count, const void *buffer)
{
    const struct block_device_ops *ops = NULL;
    int erc = block_io_enter(dev, &ops);
    if (erc != 0) {
        debug_block("block: write on invalid/unplugged device (%d)\n", erc);
        return erc;
    }

    int ret = -EINVAL;
    if (dev->read_only) {
        ret = -EROFS;
        goto out;
    }
    if (!ops || !ops->write) {
        ret = -EROFS;
        goto out;
    }
    if (count > 0 && !buffer)
        goto out;
    if (lba + count < lba)
        goto out;
    if (count == 0) {
        ret = (lba <= dev->sector_count) ? 0 : -EINVAL;
        goto out;
    }
    if (lba + count > dev->sector_count) {
        debug_block("block: write past end of device\n");
        goto out;
    }

    // ARCH-6: same physical-disk-only rule as the read path above.
    if (dev->parent == NULL) {
        ret = bcache_write_sectors(dev, lba, count, buffer);
    } else {
        ret = ops->write(dev, lba, count, buffer);
    }
    if (ret != 0)
        dev->last_error = ret;

out:
    block_io_leave(dev);
    return ret;
}

// ── Flush ─────────────────────────────────────────────────────────
int block_device_flush(block_device_t *dev)
{
    const struct block_device_ops *ops = NULL;
    int erc = block_io_enter(dev, &ops);
    if (erc != 0)
        return erc;

    int ret = 0;
    // ARCH-6: software write-back first — the driver flush callback is
    // optional but the dirty data must reach the backend regardless.
    if (dev->parent == NULL) {
        int cret = bcache_flush_device(dev);
        if (cret != 0) {
            dev->last_error = cret;
            ret = cret;
            goto out;
        }
    }

    if (ops && ops->flush) {
        ret = ops->flush(dev);
        if (ret != 0)
            dev->last_error = ret;
    }

out:
    block_io_leave(dev);
    return ret;
}

// ── Enumeration ───────────────────────────────────────────────────

block_device_t *block_device_get(int index)
{
    if (index < 0)
        return NULL;

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    block_device_t *found = NULL;
    int current = 0;
    for (list_t *n = list_next(&g_registry); n && n != &g_registry; n = list_next(n)) {
        struct block_device_entry *e = container_of(n, struct block_device_entry, node);
        if (current == index) {
            found = &e->dev;
            break;
        }
        current++;
    }
    spin_unlock_irqrestore(&g_registry_lock, flags);
    return found;
}

block_device_t *block_device_find_by_name(const char *name)
{
    if (!name || name[0] == '\0')
        return NULL;

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    for (list_t *n = list_next(&g_registry); n && n != &g_registry; n = list_next(n)) {
        struct block_device_entry *e = container_of(n, struct block_device_entry, node);
        if (strcmp(e->dev.name, name) == 0 && e->dev.present) {
            spin_unlock_irqrestore(&g_registry_lock, flags);
            return &e->dev;
        }
    }
    spin_unlock_irqrestore(&g_registry_lock, flags);
    return NULL;
}

int block_device_count(void)
{
    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    int count = 0;
    for (list_t *n = list_next(&g_registry); n && n != &g_registry; n = list_next(n))
        count++;
    spin_unlock_irqrestore(&g_registry_lock, flags);
    return count;
}

int block_snapshot_procfs(struct procfs_block_entry *out, size_t max_entries)
{
    if (!out || max_entries == 0)
        return 0;

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);
    size_t count = 0;
    for (list_t *n = list_next(&g_registry);
         n && n != &g_registry && count < max_entries;
         n = list_next(n)) {
        struct block_device_entry *e = container_of(n, struct block_device_entry, node);
        struct procfs_block_entry *dst = &out[count++];
        memset(dst, 0, sizeof(*dst));
        strncpy(dst->name, e->dev.name, sizeof(dst->name) - 1);
        if (e->dev.parent && e->dev.parent->name[0])
            strncpy(dst->parent, e->dev.parent->name, sizeof(dst->parent) - 1);
        dst->sector_count = e->dev.sector_count;
        dst->sector_size = e->dev.sector_size;
        dst->is_partition = (e->dev.kind == BLOCK_PARTITION) ? 1u : 0u;
        dst->ro = (!e->dev.ops || !e->dev.ops->write) ? 1u : 0u;
        dst->present = e->dev.present ? 1u : 0u;
    }
    spin_unlock_irqrestore(&g_registry_lock, flags);
    return (int)count;
}

// ── Host-test reset ───────────────────────────────────────────────
#ifdef OS01_HOST_TEST
// Host-test only.  Drops every registered and every retired device so
// a test case starts from a known state.  Production has no equivalent:
// published objects live until power-off.
void block_device_reset_for_test(void)
{
    // Drop cache entries (no writeback) before the device objects vanish.
    bcache_reset_for_test();

    uint64_t flags = spin_lock_irqsave(&g_registry_lock);

    list_t *lists[2] = { &g_registry, &g_retired };
    for (int i = 0; i < 2; i++) {
        list_t *n = list_next(lists[i]);
        while (n && n != lists[i]) {
            list_t *next = list_next(n);
            struct block_device_entry *e = container_of(n, struct block_device_entry, node);
            list_del(n);
            kfree(e);
            n = next;
        }
    }

    spin_unlock_irqrestore(&g_registry_lock, flags);
}
#endif
