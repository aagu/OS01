// kernel/fs/tmpfs.c — Memory-backed filesystem (tmpfs) with full VFS ops.
//
// All data lives in 4KB pages allocated via the PMM subpage pool.
// Files grow on demand: writes that exceed the current block count allocate
// new pages.  Directories store child pointers in dynamic arrays (kmalloc).
//
// VFS root-node convention: vfs_mount() sets the root vfs_node's fs_data to
// NULL and stores the per-mount context (tmpfs_mount_ctx_t: mutex + root
// node) in mount->fs_data.  Every ops function uses tmpfs_get_node() to
// resolve the internal tmpfs_node_t pointer, falling back to the context's
// root when node->fs_data is NULL (i.e. for the root).

#include <fs/tmpfs.h>
#include <fs/vfs.h>
#include <fs/file.h>
#include <memory/shared_backing.h>
#include <core/debug.h>
#include <memory/pmm.h>      // alloc_4k_page, free_4k_page
#include <memory/memory.h>    // Phy_To_Virt, Virt_To_Phy
#include <memory/slab.h>      // kmalloc, kfree
#include <string.h>
#include <stdlib.h>          // calloc
#include <errno.h>
#include <sync/mutex.h>

#define TMPFS_CHILDREN_INIT_CAP 8

// ── Forward declaration — create/mkdir reference ops table ───────
static const vfs_inode_ops_t tmpfs_iops;
static const vfs_file_ops_t tmpfs_fops;

// ── Block metadata (kmalloc'd, singly-linked list) ──────────────
// Each block represents one 4KB page at a given block index.
typedef struct tmpfs_block_ptr {
    struct tmpfs_block_ptr *next;
    uint64_t                blk_idx;
    void                   *page;   // Phy_To_Virt(alloc_4k_page()) → 4096 bytes
} tmpfs_block_ptr_t;

// ── tmpfs inode (internal) ──────────────────────────────────────
typedef struct tmpfs_node {
    char               name[256];
    uint8_t            type;
    bool               is_memfd;
    uint32_t           seals;
    uint32_t           refcount;
    uint64_t           ino;
    uint64_t           size;
    uint32_t           mode;
    uint32_t           uid;
    uint32_t           gid;
    uint32_t           nlink;
    uint64_t           atime;
    uint64_t           mtime;
    uint64_t           ctime;
    struct tmpfs_node *parent;

    // File: contiguous block prefix, followed by any truncate-created holes.
    tmpfs_block_ptr_t *first_block;
    tmpfs_block_ptr_t *last_block;
    tmpfs_block_ptr_t *last_lookup;

    // Directory: children array
    struct tmpfs_node **children;
    int                 child_count;
    int                 child_cap;

    // Symlink: stored target, NUL-terminated (capped at VFS_NAME_MAX-1
    // chars so path-walk splicing can always re-terminate its buffer).
    char               target[VFS_NAME_MAX];
} tmpfs_node_t;

// ── Per-mount context (ARCH-6) ──────────────────────────────
// One scheduler-backed mutex per tmpfs mount instead of one global lock.
typedef struct tmpfs_mount_ctx {
    mutex_t       lock;   // per-mount big lock, mutex_init at mount time
    tmpfs_node_t *root;   // filesystem root node (was mount->fs_data directly)
} tmpfs_mount_ctx_t;

static inline tmpfs_mount_ctx_t *tmpfs_ctx_of(struct vfs_node *node)
{
    if (!node || !node->mount) return NULL;
    return (tmpfs_mount_ctx_t *)node->mount->fs_data;
}

static inline tmpfs_node_t *tmpfs_root_of(struct vfs_node *node)
{
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    return ctx ? ctx->root : NULL;
}

// Scheduler-backed per-mount lock; no-op while vfs_sched_ready() is false
// (boot, or host tests that did not opt in), same exemption as vfs_ns_lock.
static inline void tmpfs_lock_ctx(tmpfs_mount_ctx_t *ctx)
{
    if (ctx && vfs_sched_ready())
        mutex_lock(&ctx->lock);
}

static inline void tmpfs_unlock_ctx(tmpfs_mount_ctx_t *ctx)
{
    if (ctx && vfs_sched_ready())
        mutex_unlock(&ctx->lock);
}

static inline void tmpfs_node_get_locked(tmpfs_node_t *tn)
{
    if (tn) __sync_add_and_fetch(&tn->refcount, 1);
}

static inline uint32_t tmpfs_node_put_locked(tmpfs_node_t *tn)
{
    if (!tn) return 1;
    return __sync_sub_and_fetch(&tn->refcount, 1);
}

static void tmpfs_free_blocks(tmpfs_node_t *tn);

static void tmpfs_destroy_node_unlocked(tmpfs_node_t *tn)
{
    if (!tn) return;
    tmpfs_free_blocks(tn);
    if (tn->children) {
        kfree(tn->children);
        tn->children = NULL;
    }
    kfree(tn);
}

// ── Resolve tmpfs_node from vfs_node ────────────────────────────
// vfs_mount() stores the root tmpfs_node_t in mount->fs_data and sets
// node->fs_data = NULL for the root vfs_node.  Subdirectory/file nodes
// get their tmpfs_node_t pointer in node->fs_data via create/mkdir or
// vfs_lookup → entry.ino.  This helper handles both cases.

static inline tmpfs_node_t *tmpfs_get_node(struct vfs_node *node)
{
    if (!node) return NULL;
    if (node->fs_data)
        return (tmpfs_node_t *)node->fs_data;
    return tmpfs_root_of(node);
}

// ═══════════════════════════════════════════════════════════════════
//  Helper functions
// ═══════════════════════════════════════════════════════════════════

static tmpfs_block_ptr_t *tmpfs_find_block(tmpfs_node_t *tn, uint64_t blk_idx)
{
    if (!tn->last_block || blk_idx > tn->last_block->blk_idx)
        return NULL;

    // Sequential page writeback and reads can resume from the previous hit.
    tmpfs_block_ptr_t *bp = tn->first_block;
    if (blk_idx == tn->last_block->blk_idx)
        bp = tn->last_block;
    else if (tn->last_lookup && tn->last_lookup->blk_idx <= blk_idx)
        bp = tn->last_lookup;
    while (bp->blk_idx < blk_idx)
        bp = bp->next;
    tn->last_lookup = bp;
    return bp;
}

static int tmpfs_grow_to(tmpfs_node_t *tn, uint64_t last_blk)
{
    // Growth only appends blocks, and truncation only removes a suffix.
    // The allocated tail, not file size, determines where growth starts.
    uint64_t first_new = tn->last_block ? tn->last_block->blk_idx + 1 : 0;
    for (uint64_t i = first_new; i <= last_blk; i++) {
        tmpfs_block_ptr_t *bp = kmalloc(sizeof(tmpfs_block_ptr_t));
        if (!bp) return -1;
        bp->blk_idx = i;
        uint64_t phys = alloc_4k_page();  // returns uint64_t physical address
        if (!phys) { kfree(bp); return -1; }
        bp->page = (void *)Phy_To_Virt(phys);
        memset(bp->page, 0, 4096);
        bp->next = NULL;

        if (!tn->first_block) {
            tn->first_block = bp;
            tn->last_block  = bp;
        } else {
            tn->last_block->next = bp;
            tn->last_block       = bp;
        }
    }
    return 0;
}

static void tmpfs_free_blocks(tmpfs_node_t *tn)
{
    tmpfs_block_ptr_t *bp = tn->first_block;
    while (bp) {
        tmpfs_block_ptr_t *next = bp->next;
        if (bp->page) free_4k_page(Virt_To_Phy(bp->page));
        kfree(bp);
        bp = next;
    }
    tn->first_block = NULL;
    tn->last_block  = NULL;
    tn->last_lookup = NULL;
}

static void tmpfs_truncate_blocks(tmpfs_node_t *tn, uint64_t new_size)
{
    tn->last_lookup = NULL;
    uint64_t last_keep = (new_size > 0) ? ((new_size - 1) / 4096) : 0;
    tmpfs_block_ptr_t *prev = NULL;
    tmpfs_block_ptr_t *bp   = tn->first_block;

    while (bp) {
        if (bp->blk_idx > last_keep) {
            if (bp->page) free_4k_page(Virt_To_Phy(bp->page));
            tmpfs_block_ptr_t *next = bp->next;
            kfree(bp);
            if (prev) prev->next = next;
            else tn->first_block = next;
            if (bp == tn->last_block) tn->last_block = prev;
            bp = next;
        } else {
            prev = bp;
            bp   = bp->next;
        }
    }
}

static int tmpfs_find_child(tmpfs_node_t *dir, const char *name)
{
    for (int i = 0; i < dir->child_count; i++) {
        if (strcmp(dir->children[i]->name, name) == 0)
            return i;
    }
    return -1;
}

// ═══════════════════════════════════════════════════════════════════
//  VFS ops
// ═══════════════════════════════════════════════════════════════════

static int tmpfs_vfs_read(struct vfs_node *node, uint64_t offset,
                           uint64_t size, void *buffer)
{
    if (!node || !buffer || size == 0) return 0;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *tn = tmpfs_get_node(node);
    if (!tn) { tmpfs_unlock_ctx(ctx); return 0; }
    if (offset >= tn->size) { tmpfs_unlock_ctx(ctx); return 0; }
    if (offset + size > tn->size) size = tn->size - offset;

    uint8_t *out = (uint8_t *)buffer;
    uint64_t remaining = size;
    uint64_t pos = offset;

    while (remaining > 0) {
        uint64_t blk_idx = pos / 4096;
        uint32_t blk_off = (uint32_t)(pos % 4096);
        tmpfs_block_ptr_t *bp = tmpfs_find_block(tn, blk_idx);
        if (!bp) {
            /* Sparse hole (e.g. truncate-extend): zero-fill the chunk and
             * keep walking — matches the aarch64 file fault zero-fill. */
            uint32_t chunk = 4096 - blk_off;
            if (chunk > remaining) chunk = (uint32_t)remaining;
            memset(out, 0, chunk);
            out       += chunk;
            pos       += chunk;
            remaining -= chunk;
            continue;
        }

        uint32_t chunk = 4096 - blk_off;
        if (chunk > remaining) chunk = (uint32_t)remaining;
        memcpy(out, (uint8_t *)bp->page + blk_off, chunk);
        out       += chunk;
        pos       += chunk;
        remaining -= chunk;
    }
    tmpfs_unlock_ctx(ctx);
    return (int)size;
}

/* The write body with the mount mutex ALREADY held.  The append hook
 * reuses it, so a plain write and an append share the SAME
 * serialization boundary — that is what makes an append atomic with
 * respect to the other writers of the same filesystem. */
static int tmpfs_write_locked(tmpfs_node_t *tn, struct vfs_node *node,
                              uint64_t offset, uint64_t size, void *buffer)
{
    uint64_t end_pos = offset + size;
    uint64_t last_blk = (end_pos > 0) ? ((end_pos - 1) / 4096) : 0;
    if (tmpfs_grow_to(tn, last_blk) != 0) return -1;
    if (end_pos > tn->size) tn->size = end_pos;
    node->size = tn->size;

    uint8_t *in = (uint8_t *)buffer;
    uint64_t remaining = size;
    uint64_t pos = offset;

    while (remaining > 0) {
        uint64_t blk_idx = pos / 4096;
        uint32_t blk_off = (uint32_t)(pos % 4096);
        tmpfs_block_ptr_t *bp = tmpfs_find_block(tn, blk_idx);
        if (!bp) return -1;

        uint32_t chunk = 4096 - blk_off;
        if (chunk > remaining) chunk = (uint32_t)remaining;
        memcpy((uint8_t *)bp->page + blk_off, in, chunk);
        in        += chunk;
        pos       += chunk;
        remaining -= chunk;
    }
    if (node->mount) {
        /* Lock order: the mount mutex is held, the active lock is taken
         * inside it. */
        uint64_t sync_ino = tn->ino ? tn->ino : (uint64_t)(uintptr_t)tn;
        spin_lock(&node->mount->active_lock);
        vfs_active_nodes_sync_size_locked(node->mount, sync_ino,
                                          tn->size, tn->mtime);
        spin_unlock(&node->mount->active_lock);
    }
    return (int)size;
}

static int tmpfs_vfs_write(struct vfs_node *node, uint64_t offset,
                            uint64_t size, void *buffer)
{
    if (!node || !buffer || size == 0) return 0;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *tn = tmpfs_get_node(node);
    if (!tn) { tmpfs_unlock_ctx(ctx); return 0; }

    int n = tmpfs_write_locked(tn, node, offset, size, buffer);
    tmpfs_unlock_ctx(ctx);
    return n;
}

/* Atomic append.  The real EOF is chosen INSIDE the mount mutex, so two
 * appenders that opened the same file independently cannot pick the same
 * offset and overwrite each other.  The file's offset is advanced to the
 * end of the COMMITTED range before the mutex is released. */
static int tmpfs_vfs_append(struct file *f, uint64_t size, const void *buffer)
{
    if (!f || !f->node || !buffer || size == 0) return -EINVAL;
    struct vfs_node *node = f->node;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *tn = tmpfs_get_node(node);
    if (!tn) { tmpfs_unlock_ctx(ctx); return -EINVAL; }
    if (tn->is_memfd) {
        if (tn->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) {
            tmpfs_unlock_ctx(ctx);
            return -EPERM;
        }
        if (size > 0 && (tn->seals & F_SEAL_GROW)) {
            tmpfs_unlock_ctx(ctx);
            return -EPERM;
        }
    }

    uint64_t offset = tn->size;              /* the real end of the file */
    int n = tmpfs_write_locked(tn, node, offset, size, (void *)buffer);
    /* A commit of zero bytes leaves the offset alone. */
    if (n > 0) f->offset = offset + (uint64_t)n;
    tmpfs_unlock_ctx(ctx);
    return n;
}

static int tmpfs_vfs_readdir(struct vfs_node *node, uint64_t index,
                              struct vfs_dirent *entry)
{
    if (!node || !entry) return -1;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *d = tmpfs_get_node(node);
    if (!d || d->type != VFS_DIR) { tmpfs_unlock_ctx(ctx); return -1; }

    if (index == 0) {
        strcpy(entry->name, ".");
        entry->type = VFS_DIR;
        entry->ino  = (uint64_t)(uintptr_t)d;
        tmpfs_unlock_ctx(ctx);
        return 0;
    }
    if (index == 1) {
        strcpy(entry->name, "..");
        entry->type = VFS_DIR;
        entry->ino  = (uint64_t)(uintptr_t)(d->parent ? d->parent : d);
        tmpfs_unlock_ctx(ctx);
        return 0;
    }

    uint64_t child_idx = index - 2;
    if (child_idx >= (uint64_t)d->child_count) {
        entry->name[0] = '\0';
        tmpfs_unlock_ctx(ctx);
        return 0;
    }

    tmpfs_node_t *child = d->children[child_idx];
    size_t nlen = strlen(child->name);
    if (nlen >= 256) nlen = 255;
    memcpy(entry->name, child->name, nlen);
    entry->name[nlen] = '\0';
    entry->type = child->type;
    entry->size = child->size;
    entry->ino  = (uint64_t)(uintptr_t)child;
    tmpfs_unlock_ctx(ctx);
    return 0;
}

static int tmpfs_vfs_create(struct vfs_node *dir, const char *name,
                            uint32_t mode, struct vfs_node **out)
{
    if (out) *out = NULL;
    if (!out || !dir || !name) return -EINVAL;
    tmpfs_node_t *new_node = calloc(1, sizeof(tmpfs_node_t));
    struct vfs_node *vn = calloc(1, sizeof(struct vfs_node));
    char *vn_name = strdup(name);
    if (!new_node || !vn || !vn_name) {
        if (new_node) kfree(new_node);
        if (vn) free(vn);
        if (vn_name) free(vn_name);
        return -ENOMEM;
    }

    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(dir);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *d = tmpfs_get_node(dir);
    bool dup = d && tmpfs_find_child(d, name) >= 0;
    if (!d || d->type != VFS_DIR || d->nlink == 0 ||
        (dir->node_flags & VFS_NODE_ORPHANED) || dup) {
        tmpfs_unlock_ctx(ctx);
        kfree(new_node);
        free(vn);
        free(vn_name);
        return dup ? -EEXIST : -EIO;
    }

    strcpy(new_node->name, name);
    new_node->type     = VFS_FILE;
    new_node->refcount = 2; // 1 for d->children[], 1 for vn
    new_node->mode     = S_IFREG | (mode & 07777u);
    new_node->nlink    = 1;
    new_node->parent   = d;

    // Expand children array: kmalloc+memcpy+kfree (NEVER realloc)
    if (d->child_count >= d->child_cap) {
        int new_cap = d->child_cap > 0 ? d->child_cap * 2 : TMPFS_CHILDREN_INIT_CAP;
        tmpfs_node_t **new_arr = kmalloc(new_cap * sizeof(tmpfs_node_t *));
        if (!new_arr) {
            tmpfs_unlock_ctx(ctx);
            kfree(new_node);
            kfree(vn);
            kfree(vn_name);
            return -ENOMEM;
        }
        if (d->children && d->child_count > 0)
            memcpy(new_arr, d->children, d->child_count * sizeof(tmpfs_node_t *));
        memset(new_arr + d->child_count, 0,
               (new_cap - d->child_count) * sizeof(tmpfs_node_t *));
        if (d->children)
            kfree(d->children);
        d->children  = new_arr;
        d->child_cap = new_cap;
    }
    d->children[d->child_count++] = new_node;

    vn->name    = vn_name;
    vn->type    = VFS_FILE;
    vn->size    = 0;
    vn->mode    = new_node->mode;
    vn->nlink   = new_node->nlink;
    vn->fs_data = new_node;
    vn->i_ops   = &tmpfs_iops;
    vn->f_ops   = &tmpfs_fops;
    vn->ino     = (uint64_t)(uintptr_t)new_node;
    vn->mount   = dir->mount;
    vn->parent  = vfs_node_get(dir);
    vn->refcount = 1;

    vfs_active_node_register(vn);
    tmpfs_unlock_ctx(ctx);
    *out = vn;
    return 0;
}

static int tmpfs_vfs_mkdir(struct vfs_node *dir, const char *name,
                           struct vfs_node **out)
{
    if (out) *out = NULL;
    if (!out || !dir || !name) return -EINVAL;
    tmpfs_node_t *new_node = calloc(1, sizeof(tmpfs_node_t));
    struct vfs_node *vn = calloc(1, sizeof(struct vfs_node));
    char *vn_name = strdup(name);
    if (!new_node || !vn || !vn_name) {
        if (new_node) kfree(new_node);
        if (vn) kfree(vn);
        if (vn_name) kfree(vn_name);
        return -ENOMEM;
    }

    new_node->children = kmalloc(TMPFS_CHILDREN_INIT_CAP * sizeof(tmpfs_node_t *));
    if (!new_node->children) {
        kfree(new_node);
        kfree(vn);
        kfree(vn_name);
        return -ENOMEM;
    }
    memset(new_node->children, 0, TMPFS_CHILDREN_INIT_CAP * sizeof(tmpfs_node_t *));
    new_node->child_cap = TMPFS_CHILDREN_INIT_CAP;

    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(dir);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *d = tmpfs_get_node(dir);
    bool dup = d && tmpfs_find_child(d, name) >= 0;
    if (!d || d->type != VFS_DIR || d->nlink == 0 ||
        (dir->node_flags & VFS_NODE_ORPHANED) || dup) {
        tmpfs_unlock_ctx(ctx);
        kfree(new_node->children);
        kfree(new_node);
        kfree(vn);
        kfree(vn_name);
        return dup ? -EEXIST : -EIO;
    }

    strcpy(new_node->name, name);
    new_node->type     = VFS_DIR;
    new_node->refcount = 2; // 1 for d->children[], 1 for vn
    new_node->mode     = S_IFDIR | 0755;
    new_node->nlink    = 2;
    new_node->parent   = d;

    if (d->child_count >= d->child_cap) {
        int new_cap = d->child_cap > 0 ? d->child_cap * 2 : TMPFS_CHILDREN_INIT_CAP;
        tmpfs_node_t **new_arr = kmalloc(new_cap * sizeof(tmpfs_node_t *));
        if (!new_arr) {
            tmpfs_unlock_ctx(ctx);
            kfree(new_node->children);
            kfree(new_node);
            kfree(vn);
            kfree(vn_name);
            return -ENOMEM;
        }
        if (d->children && d->child_count > 0)
            memcpy(new_arr, d->children, d->child_count * sizeof(tmpfs_node_t *));
        memset(new_arr + d->child_count, 0,
               (new_cap - d->child_count) * sizeof(tmpfs_node_t *));
        if (d->children)
            kfree(d->children);
        d->children  = new_arr;
        d->child_cap = new_cap;
    }
    d->children[d->child_count++] = new_node;

    vn->name    = vn_name;
    vn->type    = VFS_DIR;
    vn->size    = 0;
    vn->mode    = new_node->mode;
    vn->nlink   = new_node->nlink;
    vn->fs_data = new_node;
    vn->i_ops   = &tmpfs_iops;
    vn->f_ops   = &tmpfs_fops;
    vn->ino     = (uint64_t)(uintptr_t)new_node;
    vn->mount   = dir->mount;
    vn->parent  = vfs_node_get(dir);
    vn->refcount = 1;

    vfs_active_node_register(vn);
    tmpfs_unlock_ctx(ctx);
    *out = vn;
    return 0;
}

// ── VFS symlink (create) ────────────────────────────────────────
// Creates a symlink named `name` in `dir` pointing at `target`.  The
// target is stored verbatim (absolute or relative) — path resolution
// splicing stays in VFS.  Same node lifecycle as create/mkdir: the
// internal node is published in the parent's children array (refcount
// 2: one for the dirent, one for the new vfs_node wrapper).
static int tmpfs_vfs_symlink(struct vfs_node *dir, const char *name,
                             const char *target)
{
    if (!dir || !name || !target || target[0] == '\0') return -EINVAL;
    tmpfs_node_t *new_node = calloc(1, sizeof(tmpfs_node_t));
    struct vfs_node *vn = calloc(1, sizeof(struct vfs_node));
    char *vn_name = strdup(name);
    if (!new_node || !vn || !vn_name) {
        if (new_node) kfree(new_node);
        if (vn) free(vn);
        if (vn_name) free(vn_name);
        return -ENOMEM;
    }

    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(dir);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *d = tmpfs_get_node(dir);
    bool dup = d && tmpfs_find_child(d, name) >= 0;
    if (!d || d->type != VFS_DIR || d->nlink == 0 ||
        (dir->node_flags & VFS_NODE_ORPHANED) || dup) {
        tmpfs_unlock_ctx(ctx);
        kfree(new_node);
        free(vn);
        free(vn_name);
        return dup ? -EEXIST : -EIO;
    }

    strcpy(new_node->name, name);
    new_node->type     = VFS_SYMLINK;
    new_node->refcount = 2; // 1 for d->children[], 1 for vn
    new_node->mode     = S_IFLNK | 0777;
    new_node->nlink    = 1;
    new_node->parent   = d;
    strncpy(new_node->target, target, sizeof(new_node->target) - 1);
    new_node->target[sizeof(new_node->target) - 1] = '\0';
    new_node->size     = strlen(new_node->target);

    // Expand children array: kmalloc+memcpy+kfree (NEVER realloc)
    if (d->child_count >= d->child_cap) {
        int new_cap = d->child_cap > 0 ? d->child_cap * 2 : TMPFS_CHILDREN_INIT_CAP;
        tmpfs_node_t **new_arr = kmalloc(new_cap * sizeof(tmpfs_node_t *));
        if (!new_arr) {
            tmpfs_unlock_ctx(ctx);
            kfree(new_node);
            kfree(vn);
            kfree(vn_name);
            return -ENOMEM;
        }
        if (d->children && d->child_count > 0)
            memcpy(new_arr, d->children, d->child_count * sizeof(tmpfs_node_t *));
        memset(new_arr + d->child_count, 0,
               (new_cap - d->child_count) * sizeof(tmpfs_node_t *));
        if (d->children)
            kfree(d->children);
        d->children  = new_arr;
        d->child_cap = new_cap;
    }
    d->children[d->child_count++] = new_node;

    vn->name    = vn_name;
    vn->type    = VFS_SYMLINK;
    vn->size    = new_node->size;
    vn->mode    = new_node->mode;
    vn->nlink   = new_node->nlink;
    vn->fs_data = new_node;
    vn->i_ops   = &tmpfs_iops;
    vn->f_ops   = &tmpfs_fops;
    vn->ino     = (uint64_t)(uintptr_t)new_node;
    vn->mount   = dir->mount;
    vn->parent  = vfs_node_get(dir);
    vn->refcount = 1;

    vfs_active_node_register(vn);
    tmpfs_unlock_ctx(ctx);
    return 0;
}

// ── VFS readlink ────────────────────────────────────────────────
// Copies the stored target (without NUL) into buf, POSIX readlink
// style: returns the number of bytes placed in buf, or a negative errno.
static int tmpfs_iop_readlink(struct vfs_node *node, char *buf, size_t size)
{
    if (!node || !buf || size == 0) return -EINVAL;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *tn = tmpfs_get_node(node);
    if (!tn || tn->type != VFS_SYMLINK) {
        tmpfs_unlock_ctx(ctx);
        return -EINVAL;
    }
    size_t tlen = strlen(tn->target);
    if (tlen > size) tlen = size;
    memcpy(buf, tn->target, tlen);
    tmpfs_unlock_ctx(ctx);
    return (int)tlen;
}

static int tmpfs_vfs_unlink(struct vfs_node *dir, const char *name)
{
    if (!dir || !name) return -1;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(dir);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *d = tmpfs_get_node(dir);
    if (!d || d->type != VFS_DIR) { tmpfs_unlock_ctx(ctx); return -1; }
    int idx = tmpfs_find_child(d, name);
    if (idx < 0) { tmpfs_unlock_ctx(ctx); return -1; }

    tmpfs_node_t *child = d->children[idx];
    d->children[idx] = d->children[d->child_count - 1];
    d->child_count--;
    child->nlink = 0;
    child->parent = NULL;

    if (dir->mount) {
        spin_lock(&dir->mount->active_lock);
        vfs_active_nodes_mark_orphaned_locked(dir->mount, (uint64_t)(uintptr_t)child);
        spin_unlock(&dir->mount->active_lock);
    }

    uint32_t rem = tmpfs_node_put_locked(child);
    tmpfs_unlock_ctx(ctx);

    if (rem == 0) {
        tmpfs_destroy_node_unlocked(child);
    }
    return 0;
}

static int tmpfs_vfs_rmdir(struct vfs_node *dir, const char *name)
{
    if (!dir || !name) return -1;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(dir);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *d = tmpfs_get_node(dir);
    if (!d || d->type != VFS_DIR) { tmpfs_unlock_ctx(ctx); return -1; }
    int idx = tmpfs_find_child(d, name);
    if (idx < 0) { tmpfs_unlock_ctx(ctx); return -1; }
    tmpfs_node_t *child = d->children[idx];
    if (child->type != VFS_DIR) { tmpfs_unlock_ctx(ctx); return -ENOTDIR; }
    if (child->child_count > 0) { tmpfs_unlock_ctx(ctx); return -1; }  // not empty

    d->children[idx] = d->children[d->child_count - 1];
    d->child_count--;
    child->nlink = 0;
    child->parent = NULL;

    if (dir->mount) {
        spin_lock(&dir->mount->active_lock);
        vfs_active_nodes_mark_orphaned_locked(dir->mount, (uint64_t)(uintptr_t)child);
        spin_unlock(&dir->mount->active_lock);
    }

    uint32_t rem = tmpfs_node_put_locked(child);
    tmpfs_unlock_ctx(ctx);

    if (rem == 0) {
        tmpfs_destroy_node_unlocked(child);
    }
    return 0;
}

static int tmpfs_vfs_rename(struct vfs_node *olddir, const char *oldname,
                             struct vfs_node *newdir, const char *newname)
{
    if (!olddir || !oldname || !newdir || !newname) return -1;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(olddir);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *od = tmpfs_get_node(olddir);
    tmpfs_node_t *nd = tmpfs_get_node(newdir);
    if (!od || !nd) { tmpfs_unlock_ctx(ctx); return -1; }
    int idx = tmpfs_find_child(od, oldname);
    if (idx < 0) { tmpfs_unlock_ctx(ctx); return -1; }

    int dst_idx = tmpfs_find_child(nd, newname);
    tmpfs_node_t *dst_child = (dst_idx >= 0) ? nd->children[dst_idx] : NULL;
    if (dst_child && dst_child == od->children[idx]) {
        /* Same internal node (e.g. oldpath == newpath): POSIX no-op success.
         * Keeps the dirent, link count and active node intact so callers
         * holding the old node keep a usable reference. */
        tmpfs_unlock_ctx(ctx);
        return 0;
    }

    // Ensure capacity in newdir before modifying any node state
    if (!dst_child && nd->child_count >= nd->child_cap) {
        int new_cap = nd->child_cap > 0 ? nd->child_cap * 2 : TMPFS_CHILDREN_INIT_CAP;
        tmpfs_node_t **new_arr = kmalloc(new_cap * sizeof(tmpfs_node_t *));
        if (!new_arr) {
            tmpfs_unlock_ctx(ctx);
            return -1;
        }
        if (nd->children && nd->child_count > 0)
            memcpy(new_arr, nd->children, nd->child_count * sizeof(tmpfs_node_t *));
        memset(new_arr + nd->child_count, 0,
               (new_cap - nd->child_count) * sizeof(tmpfs_node_t *));
        if (nd->children)
            kfree(nd->children);
        nd->children  = new_arr;
        nd->child_cap = new_cap;
    }

    if (dst_child) {
        if (dst_child->type == VFS_DIR && dst_child->child_count > 0) {
            tmpfs_unlock_ctx(ctx);
            return -1;
        }
        dst_child->nlink = 0;
        dst_child->parent = NULL;
        if (newdir->mount) {
            spin_lock(&newdir->mount->active_lock);
            vfs_active_nodes_mark_orphaned_locked(newdir->mount, (uint64_t)(uintptr_t)dst_child);
            spin_unlock(&newdir->mount->active_lock);
        }
        nd->children[dst_idx] = nd->children[nd->child_count - 1];
        nd->child_count--;
        if (od == nd) idx = tmpfs_find_child(od, oldname);
    }

    tmpfs_node_t *child = od->children[idx];
    strncpy(child->name, newname, sizeof(child->name) - 1);
    child->name[sizeof(child->name) - 1] = '\0';
    child->parent = nd;

    od->children[idx] = od->children[od->child_count - 1];
    od->child_count--;

    nd->children[nd->child_count++] = child;

    uint32_t rem_dst = dst_child ? tmpfs_node_put_locked(dst_child) : 1;
    tmpfs_unlock_ctx(ctx);

    if (dst_child && rem_dst == 0) {
        tmpfs_destroy_node_unlocked(dst_child);
    }
    return 0;
}

static int tmpfs_vfs_truncate(struct vfs_node *node, uint64_t new_size)
{
    if (!node) return -EINVAL;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *tn = tmpfs_get_node(node);
    if (!tn) { tmpfs_unlock_ctx(ctx); return -EINVAL; }
    if (tn->is_memfd) {
        if (tn->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) {
            tmpfs_unlock_ctx(ctx);
            return -EPERM;
        }
        if (new_size < tn->size && (tn->seals & F_SEAL_SHRINK)) {
            tmpfs_unlock_ctx(ctx);
            return -EPERM;
        }
        if (new_size > tn->size && (tn->seals & F_SEAL_GROW)) {
            tmpfs_unlock_ctx(ctx);
            return -EPERM;
        }
    }
    tmpfs_truncate_blocks(tn, new_size);
    tn->size = new_size;
    node->size = new_size;
    if (node->mount) {
        uint64_t sync_ino = tn->ino ? tn->ino : (uint64_t)(uintptr_t)tn;
        spin_lock(&node->mount->active_lock);
        vfs_active_nodes_sync_size_locked(node->mount, sync_ino,
                                          tn->size, tn->mtime);
        spin_unlock(&node->mount->active_lock);
    }
    tmpfs_unlock_ctx(ctx);
    return 0;
}

static int tmpfs_iop_lookup(struct vfs_node *dir, const char *name,
                            struct vfs_node **out)
{
    if (!out) return -EINVAL;
    *out = NULL;
    if (!dir || !name) return -EINVAL;

    struct vfs_node *vn = calloc(1, sizeof(struct vfs_node));
    char *vn_name = kmalloc(VFS_NAME_MAX);
    if (!vn || !vn_name) {
        if (vn) free(vn);
        if (vn_name) kfree(vn_name);
        return -ENOMEM;
    }

    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(dir);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *d = tmpfs_get_node(dir);
    if (!d || d->type != VFS_DIR) {
        tmpfs_unlock_ctx(ctx);
        kfree(vn_name);
        free(vn);
        return -ENOTDIR;
    }

    int idx = tmpfs_find_child(d, name);
    if (idx < 0) {
        tmpfs_unlock_ctx(ctx);
        kfree(vn_name);
        free(vn);
        return -ENOENT;
    }

    tmpfs_node_t *tn = d->children[idx];
    tmpfs_node_get_locked(tn);

    strncpy(vn_name, tn->name, VFS_NAME_MAX - 1);
    vn_name[VFS_NAME_MAX - 1] = '\0';

    vn->name    = vn_name;
    vn->type    = tn->type;
    vn->ino     = (uint64_t)(uintptr_t)tn;
    vn->size    = tn->size;
    vn->mode    = tn->mode ? tn->mode : ((tn->type == VFS_DIR) ? (S_IFDIR | 0755) : (S_IFREG | 0755));
    vn->uid     = tn->uid;
    vn->gid     = tn->gid;
    vn->nlink   = tn->nlink;
    vn->atime   = tn->atime;
    vn->mtime   = tn->mtime;
    vn->ctime   = tn->ctime;
    vn->fs_data = tn;
    vn->i_ops   = &tmpfs_iops;
    vn->f_ops   = &tmpfs_fops;
    vn->mount   = dir->mount;
    vn->parent  = vfs_node_get(dir);
    vn->refcount = 1;

    vfs_active_node_register(vn);
    tmpfs_unlock_ctx(ctx);
    *out = vn;
    return 0;
}

static int tmpfs_iop_getattr(struct vfs_node *node, struct stat *buf)
{
    if (!node || !buf) return -1;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    tmpfs_node_t *tn = tmpfs_get_node(node);
    if (tn) {
        node->size  = tn->size;
        node->mode  = tn->mode ? tn->mode : node->mode;
        node->uid   = tn->uid;
        node->gid   = tn->gid;
        node->nlink = tn->nlink;
        node->atime = tn->atime;
        node->mtime = tn->mtime;
        node->ctime = tn->ctime;
    }
    tmpfs_unlock_ctx(ctx);
    return vfs_generic_getattr(node, buf);
}

static void tmpfs_iop_evict_node(struct vfs_node *node)
{
    if (!node || !node->mount) return;
    if (node == node->mount->root) return;

    tmpfs_node_t *tn = (tmpfs_node_t *)node->fs_data;
    tmpfs_mount_ctx_t *ctx = tmpfs_ctx_of(node);
    tmpfs_lock_ctx(ctx);
    spin_lock(&node->mount->active_lock);
    vfs_active_node_unregister_locked(node->mount, node);
    spin_unlock(&node->mount->active_lock);

    uint32_t rem = tn ? tmpfs_node_put_locked(tn) : 1;
    tmpfs_unlock_ctx(ctx);

    if (tn && rem == 0) {
        tmpfs_destroy_node_unlocked(tn);
    }
}

static const vfs_inode_ops_t tmpfs_iops = {
    .lookup     = tmpfs_iop_lookup,
    .getattr    = tmpfs_iop_getattr,
    .evict_node = tmpfs_iop_evict_node,
    .create     = tmpfs_vfs_create,
    .unlink     = tmpfs_vfs_unlink,
    .mkdir      = tmpfs_vfs_mkdir,
    .rmdir      = tmpfs_vfs_rmdir,
    .rename     = tmpfs_vfs_rename,
    .truncate   = tmpfs_vfs_truncate,
    .symlink    = tmpfs_vfs_symlink,
    .readlink   = tmpfs_iop_readlink,
};

static const vfs_file_ops_t tmpfs_fops = {
    .read     = tmpfs_vfs_read,
    .write    = tmpfs_vfs_write,
    .append   = tmpfs_vfs_append,
    .readdir  = tmpfs_vfs_readdir,
};

// ═══════════════════════════════════════════════════════════════════
//  Initialization
// ═══════════════════════════════════════════════════════════════════

static void tmpfs_free_node(tmpfs_node_t *tn)
{
    if (!tn) return;
    if (tn->children) {
        for (int i = 0; i < tn->child_count; i++) {
            if (tn->children[i]) {
                tmpfs_free_node(tn->children[i]);
                tn->children[i] = NULL;
            }
        }
    }
    tmpfs_destroy_node_unlocked(tn);
}

static void tmpfs_fs_unmount(struct vfs_mount *mp)
{
    if (!mp || !mp->fs_data) return;
    tmpfs_mount_ctx_t *ctx = (tmpfs_mount_ctx_t *)mp->fs_data;
    tmpfs_lock_ctx(ctx);
    tmpfs_free_node(ctx->root);
    tmpfs_unlock_ctx(ctx);
    kfree(ctx);
    mp->fs_data = NULL;
}

static int tmpfs_fs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)dev;
    (void)data;
    tmpfs_node_t *root = calloc(1, sizeof(tmpfs_node_t));
    if (!root) {
        debug_fs("tmpfs: root allocation failed\n");
        return -ENOMEM;
    }
    root->type = VFS_DIR;
    root->refcount = 1;
    root->mode = S_IFDIR | 0755;
    root->nlink = 2;
    strcpy(root->name, "/");
    root->children = kmalloc(TMPFS_CHILDREN_INIT_CAP * sizeof(tmpfs_node_t *));
    if (!root->children) {
        kfree(root);
        debug_fs("tmpfs: children array allocation failed\n");
        return -ENOMEM;
    }
    root->child_cap = TMPFS_CHILDREN_INIT_CAP;
    root->parent    = NULL;

    tmpfs_mount_ctx_t *ctx = calloc(1, sizeof(tmpfs_mount_ctx_t));
    if (!ctx) {
        tmpfs_free_node(root);
        debug_fs("tmpfs: mount context allocation failed\n");
        return -ENOMEM;
    }
    mutex_init(&ctx->lock);
    ctx->root = root;

    mp->i_ops = &tmpfs_iops;
    mp->f_ops = &tmpfs_fops;
    mp->fs_data = ctx;
    mp->root->i_ops = &tmpfs_iops;
    mp->root->f_ops = &tmpfs_fops;
    mp->root->ino = (uint64_t)(uintptr_t)root;
    mp->root->mode = S_IFDIR | 0755;
    mp->root->nlink = 2;
    return 0;
}

static vfs_fs_type_t tmpfs_fs_type = {
    .name     = "tmpfs",
    .fs_flags = 0,
    .mount    = tmpfs_fs_mount,
    .unmount  = tmpfs_fs_unmount,
};

int tmpfs_register_fs(void)
{
    return vfs_register_filesystem(&tmpfs_fs_type);
}

// ═══════════════════════════════════════════════════════════════════
//  memfd_create & File Sealing (anonymous tmpfs mount)
// ═══════════════════════════════════════════════════════════════════

static struct vfs_mount g_memfd_mount;
static tmpfs_mount_ctx_t g_memfd_ctx;
static volatile uint32_t g_memfd_inited = 0;
static uint64_t g_memfd_next_ino = 0;

static void tmpfs_memfd_ensure_init(void)
{
    if (__atomic_load_n(&g_memfd_inited, __ATOMIC_ACQUIRE) == 2u)
        return;
    uint32_t expected = 0;
    if (__atomic_compare_exchange_n(&g_memfd_inited, &expected, 1u, false,
                                    __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        memset(&g_memfd_mount, 0, sizeof(g_memfd_mount));
        memset(&g_memfd_ctx, 0, sizeof(g_memfd_ctx));
        g_memfd_mount.fs_type = &tmpfs_fs_type;
        g_memfd_mount.i_ops   = &tmpfs_iops;
        g_memfd_mount.f_ops   = &tmpfs_fops;
        g_memfd_mount.fs_data = &g_memfd_ctx;
        spin_init(&g_memfd_mount.active_lock);
        mutex_init(&g_memfd_ctx.lock);
        __atomic_store_n(&g_memfd_inited, 2u, __ATOMIC_RELEASE);
    } else {
        while (__atomic_load_n(&g_memfd_inited, __ATOMIC_ACQUIRE) != 2u) {
            /* spin until one-time init completes */
        }
    }
}

int tmpfs_memfd_create(const char *name, unsigned int flags, struct vfs_node **out_node)
{
    if (!out_node || !name)
        return -EINVAL;
    *out_node = NULL;
    if (flags & ~(MFD_CLOEXEC | MFD_ALLOW_SEALING))
        return -EINVAL;
    size_t nlen = strlen(name);
    if (nlen > 249)
        return -EINVAL;

    tmpfs_memfd_ensure_init();

    tmpfs_node_t *tn = calloc(1, sizeof(tmpfs_node_t));
    struct vfs_node *vn = calloc(1, sizeof(struct vfs_node));
    char *vn_name = kmalloc(VFS_NAME_MAX);
    if (!tn || !vn || !vn_name) {
        if (tn) kfree(tn);
        if (vn) free(vn);
        if (vn_name) kfree(vn_name);
        return -ENOMEM;
    }

    uint64_t ino = __sync_add_and_fetch(&g_memfd_next_ino, 1);
    memcpy(tn->name, "memfd:", 6);
    memcpy(tn->name + 6, name, nlen);
    tn->name[6 + nlen] = '\0';

    tn->type     = VFS_FILE;
    tn->is_memfd = true;
    tn->seals    = (flags & MFD_ALLOW_SEALING) ? 0u : F_SEAL_SEAL;
    tn->refcount = 1;
    tn->ino      = ino;
    tn->size     = 0;
    tn->mode     = S_IFREG | 0600;
    tn->nlink    = 1;

    strncpy(vn_name, tn->name, VFS_NAME_MAX - 1);
    vn_name[VFS_NAME_MAX - 1] = '\0';

    vn->name     = vn_name;
    vn->type     = VFS_FILE;
    vn->ino      = ino;
    vn->size     = 0;
    vn->mode     = tn->mode;
    vn->nlink    = 1;
    vn->fs_data  = tn;
    vn->i_ops    = &tmpfs_iops;
    vn->f_ops    = &tmpfs_fops;
    vn->mount    = &g_memfd_mount;
    vn->parent   = NULL;
    vn->refcount = 1;

    tmpfs_lock_ctx(&g_memfd_ctx);
    vfs_active_node_register(vn);
    tmpfs_unlock_ctx(&g_memfd_ctx);

    *out_node = vn;
    return 0;
}

int tmpfs_memfd_get_seals(struct vfs_node *node, uint32_t *out_seals)
{
    if (!node || !out_seals)
        return -EINVAL;
    if (node->mount != &g_memfd_mount)
        return -EINVAL;
    tmpfs_lock_ctx(&g_memfd_ctx);
    tmpfs_node_t *tn = (tmpfs_node_t *)node->fs_data;
    if (!tn || !tn->is_memfd) {
        tmpfs_unlock_ctx(&g_memfd_ctx);
        return -EINVAL;
    }
    *out_seals = tn->seals;
    tmpfs_unlock_ctx(&g_memfd_ctx);
    return 0;
}

int tmpfs_memfd_add_seals(struct vfs_node *node, uint32_t seals)
{
    if (!node)
        return -EINVAL;
    if (seals & ~TMPFS_MEMFD_KNOWN_SEALS)
        return -EINVAL;
    if (node->mount != &g_memfd_mount)
        return -EINVAL;
    tmpfs_lock_ctx(&g_memfd_ctx);
    tmpfs_node_t *tn = (tmpfs_node_t *)node->fs_data;
    if (!tn || !tn->is_memfd) {
        tmpfs_unlock_ctx(&g_memfd_ctx);
        return -EINVAL;
    }
    if (tn->seals & F_SEAL_SEAL) {
        tmpfs_unlock_ctx(&g_memfd_ctx);
        return -EPERM;
    }
    if ((seals & F_SEAL_WRITE) && shared_backing_writable_count(node) > 0) {
        tmpfs_unlock_ctx(&g_memfd_ctx);
        return -EBUSY;
    }
    tn->seals |= seals;
    tmpfs_unlock_ctx(&g_memfd_ctx);
    return 0;
}

int tmpfs_node_check_write_seals(struct vfs_node *node, uint64_t offset,
                                 size_t size, bool is_append)
{
    if (!node || node->mount != &g_memfd_mount)
        return 0;
    tmpfs_lock_ctx(&g_memfd_ctx);
    tmpfs_node_t *tn = (tmpfs_node_t *)node->fs_data;
    if (!tn || !tn->is_memfd) {
        tmpfs_unlock_ctx(&g_memfd_ctx);
        return 0;
    }
    if (tn->seals & (F_SEAL_WRITE | F_SEAL_FUTURE_WRITE)) {
        tmpfs_unlock_ctx(&g_memfd_ctx);
        return -EPERM;
    }
    if (size > 0 && (tn->seals & F_SEAL_GROW)) {
        if (is_append || offset > UINT64_MAX - size || offset + size > tn->size) {
            tmpfs_unlock_ctx(&g_memfd_ctx);
            return -EPERM;
        }
    }
    tmpfs_unlock_ctx(&g_memfd_ctx);
    return 0;
}

int tmpfs_init(void)
{
    tmpfs_memfd_ensure_init();
    int reg = tmpfs_register_fs();
    if (reg != 0 && reg != -EEXIST) {
        return reg;
    }
    int mnt = vfs_mount_fs("tmpfs", "/tmp", NULL, NULL);
    if (mnt == 0) {
        debug_fs("tmpfs: mounted at /tmp\n");
    }
    return mnt;
}

#ifdef OS01_SELFTEST
// Test registered by selftest_run_all() via forward declaration in selftest.c

int tmpfs_selftest_mounted(void)
{
    struct vfs_node *tmp = vfs_lookup("/tmp");
    if (!tmp) return -1;
    if (tmp->type != VFS_DIR) { vfs_node_put(tmp); return -1; }
    vfs_node_put(tmp);
    return 0;
}
#endif

#include <selftest/ktest.h>
#ifdef OS01_SELFTEST
KTEST_CASE_EX(fs, tmpfs_mounted, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              tmpfs_selftest_mounted);
#endif
