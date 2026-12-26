// kernel/fs/ext2.c
#include <fs/ext2.h>
#include <fs/file.h>
#include <core/debug.h>
#include <memory/slab.h>     // kmalloc, kfree
#include <string.h>
#include <stdlib.h>          // calloc
#include <errno.h>
#include <kernel.h>
#include <selftest/boot_services_fixture.h>
#ifndef OS01_HOST_TEST
#include <time/timekeeping.h>
#endif

// ── Per-mount big lock (ARCH-6) ──────────────────────────
// Scheduler-backed mutex in process context. vfs_sched_ready() is false
// during boot (pre-SMP, single core — no contention) and on host tests
// that did not opt in via vfs_test_set_sched_ready(); there the lock is a
// no-op exactly like vfs_ns_lock's bootstrap exemption.
static inline void ext2_lock(ext2_fs_t *fs)
{
    if (vfs_sched_ready()) {
        mutex_lock(&fs->lock);
        boot5_test_fs_locked();
    }
}

static inline void ext2_unlock(ext2_fs_t *fs)
{
    if (vfs_sched_ready())
        mutex_unlock(&fs->lock);
}

// Forward declarations for the index-chain helpers defined further
// down (the "Indirect index tables" section): the orphan-reclaim path
// frees a whole chain and sits above their definition.

#ifdef OS01_SELFTEST
static ext2_fs_t *ext2_selftest_fs;  // set by ext2_init, used by selftests
#endif

// ── Symlink fault injection (selftest only) ─────────────
// ext2_symlink_fault_hit(f) is a compile-time 0 in normal builds, so every
// injection point below folds back to the plain call with no added branch.
#ifdef OS01_SELFTEST
static enum ext2_symlink_test_fault ext2_symlink_fault = EXT2_SYMLINK_TEST_NONE;

void ext2_symlink_test_set_fault(enum ext2_symlink_test_fault fault)
{
    ext2_symlink_fault = fault;
}

static int ext2_symlink_fault_hit(enum ext2_symlink_test_fault fault)
{
    return ext2_symlink_fault == fault;
}
#else
void ext2_symlink_test_set_fault(enum ext2_symlink_test_fault fault)
{
    (void)fault;  // no-op outside KERNEL_SELFTEST builds
}
#define ext2_symlink_fault_hit(f)  0
#endif

// ── ext2 mode type bits (Linux ABI values, see man 2 stat) ─────
// Defined locally because the public header only exposes EXT2_S_IFREG/IFDIR;
// ext2_vfs_symlink/unlink both need the full type field mask.
#define EXT2_S_IFMT         0xF000
#define EXT2_S_IFLNK        0xA000

// ── Helper: resolve node->fs_data to inode number ────────
// Root mount node has fs_data=NULL (set by vfs_mount).
// Subdirectory nodes have fs_data=(void*)(uintptr_t)ino.
static uint32_t ext2_node_ino(vfs_node_t *node)
{
    if (!node->fs_data) return EXT2_ROOT_INO;  // root inode is 2
    return (uint32_t)(uintptr_t)node->fs_data;
}

// ── Block I/O helper ───────────────────────────────────
static __attribute__((noinline)) int ext2_read_block(ext2_fs_t *fs, uint32_t block, void *buf)
{
    uint64_t lba = (uint64_t)block * fs->sectors_per_block;
    return block_device_read(fs->dev, lba, fs->sectors_per_block, buf);
}

// ── Block I/O helper (write) ───────────────────────────
static __attribute__((noinline)) int ext2_write_block(ext2_fs_t *fs, uint32_t block, const void *buf)
{
    uint64_t lba = (uint64_t)block * fs->sectors_per_block;
    return block_device_write(fs->dev, lba, fs->sectors_per_block, buf);
}

static int ext2_write_block_sectors(ext2_fs_t *fs, uint32_t block,
                                    const uint8_t *block_data,
                                    uint32_t first_sec, uint32_t sec_count)
{
    uint64_t lba = (uint64_t)block * fs->sectors_per_block + first_sec;
    return block_device_write(fs->dev, lba, sec_count,
                              block_data + (size_t)first_sec * 512u);
}

#ifdef OS01_HOST_TEST
__attribute__((weak)) int block_device_flush(block_device_t *dev)
{
    return (dev && dev->ops && dev->ops->flush) ? dev->ops->flush(dev) : 0;
}
#endif

#ifdef OS01_HOST_TEST
static uint32_t s_ext2_test_fail_write_chunk = 0;
static bool     s_ext2_test_fail_write_inode = false;
static bool     s_ext2_test_fail_rename_lookup = false;

void ext2_test_write_fault(uint32_t fail_chunk, bool fail_inode)
{
    s_ext2_test_fail_write_chunk = fail_chunk;
    s_ext2_test_fail_write_inode = fail_inode;
}

void ext2_test_fail_rename_lookup(bool enable)
{
    s_ext2_test_fail_rename_lookup = enable;
}
#endif

// ── Lightweight write-ordering barrier (VER-2) ─────────
// Must only be called while holding fs->lock and NOT holding
// mount->active_lock or g_bcache_lock.
static __attribute__((noinline)) int ext2_write_barrier(ext2_fs_t *fs)
{
    if (!fs || !fs->dev)
        return -EINVAL;
    return block_device_flush(fs->dev);
}

// ── Read an inode from disk ─────────────────────────────
static __attribute__((noinline)) int ext2_read_inode(ext2_fs_t *fs, uint32_t ino, ext2_inode_t *out)
{
    if (ino == 0) return -1;
    uint32_t group = (ino - 1) / fs->inodes_per_group;
    uint32_t index = (ino - 1) % fs->inodes_per_group;
    if (group >= fs->num_block_groups) return -1;

    uint32_t table_start    = fs->bgdesc_table[group].bg_inode_table;
    uint32_t inodes_per_blk = fs->block_size / fs->inode_size;
    uint32_t block_off      = index / inodes_per_blk;
    uint32_t inode_off      = (index % inodes_per_blk) * fs->inode_size;

    uint8_t *buf = kmalloc(4096);
    if (!buf) return -ENOMEM;

    int rc = -1;
    if (ext2_read_block(fs, table_start + block_off, buf) != 0)
        goto out;
    memcpy(out, buf + inode_off, sizeof(ext2_inode_t));
    rc = 0;
out:
    kfree(buf);
    return rc;
}

// ── Write an inode to disk ─────────────────────────────
static __attribute__((noinline)) int ext2_write_inode(ext2_fs_t *fs, uint32_t ino, ext2_inode_t *inode)
{
    if (ino == 0) return -1;
    uint32_t group = (ino - 1) / fs->inodes_per_group;
    uint32_t index = (ino - 1) % fs->inodes_per_group;
    if (group >= fs->num_block_groups) return -1;

    uint32_t table_start    = fs->bgdesc_table[group].bg_inode_table;
    uint32_t inodes_per_blk = fs->block_size / fs->inode_size;
    uint32_t block_off      = index / inodes_per_blk;
    uint32_t inode_off      = (index % inodes_per_blk) * fs->inode_size;

    // Read full block, modify inode slot, write back
    uint8_t *buf = kmalloc(4096);
    if (!buf) return -ENOMEM;

    if (ext2_read_block(fs, table_start + block_off, buf) != 0) {
        kfree(buf);
        return -1;
    }
    memcpy(buf + inode_off, inode, sizeof(ext2_inode_t));
    int rc = ext2_write_block(fs, table_start + block_off, buf);
    kfree(buf);
    return rc;
}

// ── Write superblock and bgdesc table to disk ──────────
static __attribute__((noinline)) int ext2_write_superblock(ext2_fs_t *fs)
{
    uint8_t *sb_buf = kmalloc(1024);
    if (!sb_buf) return -ENOMEM;
    memcpy(sb_buf, &fs->sb_raw, sizeof(ext2_superblock_t));
    memcpy(sb_buf + sizeof(ext2_superblock_t), fs->sb_tail, sizeof(fs->sb_tail));
    if (block_device_write(fs->dev, 2, 2, sb_buf) != 0) {
        kfree(sb_buf);
        return -1;
    }
    kfree(sb_buf);  // sb_buf no longer needed — bgdesc loop uses fs->bgdesc_table

    // Write all block group descriptors
    for (uint32_t i = 0; i < fs->bgdesc_table_blocks; i++) {
        if (ext2_write_block(fs, fs->bgdesc_block + i,
            (uint8_t *)fs->bgdesc_table + i * fs->block_size) != 0)
            return -1;
    }
    return 0;
}

// ── Allocate a data block ──────────────────────────────
// Scans block bitmaps across groups, updates sb_raw + bgdesc,
// writes superblock+bgdesc to disk, zeroes the new block.
// Returns block number or 0 on failure.
static __attribute__((noinline)) uint32_t alloc_block(ext2_fs_t *fs)
{
    for (uint32_t g = 0; g < fs->num_block_groups; g++) {
        if (fs->bgdesc_table[g].bg_free_blocks_count == 0)
            continue;

        uint32_t bitmap_block = fs->bgdesc_table[g].bg_block_bitmap;
        uint8_t *buf = kmalloc(4096);
        if (!buf) return 0;
        if (ext2_read_block(fs, bitmap_block, buf) != 0) {
            kfree(buf);
            continue;
        }

        uint32_t blocks_in_group = fs->blocks_per_group;
        uint32_t bit_count = blocks_in_group;
        if (bit_count > fs->block_size * 8)
            bit_count = fs->block_size * 8;

        for (uint32_t byte_idx = 0; byte_idx < bit_count / 8; byte_idx++) {
            if (buf[byte_idx] == 0xFF) continue;
            for (int bit = 0; bit < 8; bit++) {
                if (!(buf[byte_idx] & (1u << bit))) {
                    buf[byte_idx] |= (1u << bit);
                    // Block numbers are 0-based: group * blocks_per_group + bit_position
                    uint32_t block = g * blocks_in_group + byte_idx * 8 + bit;

                    ext2_write_block(fs, bitmap_block, buf);

                    fs->bgdesc_table[g].bg_free_blocks_count--;
                    fs->sb_raw.s_free_blocks_count--;
                    ext2_write_superblock(fs);

                    // Reuse buf for zero-fill (write to disk frees buf for reuse)
                    memset(buf, 0, fs->block_size);
                    ext2_write_block(fs, block, buf);
                    kfree(buf);

                    return block;
                }
            }
        }
        kfree(buf);
    }
    return 0;
}

// ── Free a data block ──────────────────────────────────
static __attribute__((noinline)) void free_block(ext2_fs_t *fs, uint32_t block)
{
    if (block == 0) return;

    // Block numbers are 0-based: group = block / blocks_per_group
    uint32_t group = block / fs->blocks_per_group;
    if (group >= fs->num_block_groups) return;

    uint32_t index = block % fs->blocks_per_group;
    uint32_t byte_idx = index / 8;
    uint32_t bit      = index % 8;

    uint32_t bitmap_block = fs->bgdesc_table[group].bg_block_bitmap;
    uint8_t *buf = kmalloc(4096);
    if (!buf) return;
    if (ext2_read_block(fs, bitmap_block, buf) != 0) {
        kfree(buf);
        return;
    }

    buf[byte_idx] &= ~(1u << bit);
    ext2_write_block(fs, bitmap_block, buf);
    kfree(buf);

    fs->bgdesc_table[group].bg_free_blocks_count++;
    fs->sb_raw.s_free_blocks_count++;
    ext2_write_superblock(fs);
}

// ── Deferred batched data-block free (VER-2) ───────────
// Records block numbers in RAM without touching bitmaps or superblock
// until the caller has persisted inode/indirect pointer clears + barrier
// and calls ext2_free_batch_finish().
#define EXT2_FREE_BATCH_INLINE 64u

typedef struct {
    ext2_fs_t *fs;
    uint32_t   inline_blks[EXT2_FREE_BATCH_INLINE];
    uint32_t  *heap_blks;
    uint32_t   count;
    uint32_t   cap;
    uint32_t   omitted_oom;
} ext2_free_batch_t;

static void ext2_free_batch_init(ext2_free_batch_t *b, ext2_fs_t *fs)
{
    b->fs          = fs;
    b->heap_blks   = NULL;
    b->count       = 0;
    b->cap         = EXT2_FREE_BATCH_INLINE;
    b->omitted_oom = 0;
}

static void ext2_free_batch_discard(ext2_free_batch_t *b)
{
    if (!b)
        return;
    if (b->heap_blks) {
        kfree(b->heap_blks);
        b->heap_blks = NULL;
    }
    b->count = 0;
    b->cap   = 0;
}

static void ext2_free_batch_add(ext2_free_batch_t *b, uint32_t block)
{
    if (!b || block == 0)
        return;
    if (b->count == b->cap) {
        uint32_t new_cap = b->cap ? b->cap * 2u : EXT2_FREE_BATCH_INLINE;
        uint32_t *nb = kmalloc((size_t)new_cap * sizeof(uint32_t));
        if (!nb) {
            /* Safe leak on extreme OOM: never prematurely clear bitmaps. */
            b->omitted_oom++;
            return;
        }
        const uint32_t *src = b->heap_blks ? b->heap_blks : b->inline_blks;
        if (b->count > 0)
            memcpy(nb, src, (size_t)b->count * sizeof(uint32_t));
        if (b->heap_blks)
            kfree(b->heap_blks);
        b->heap_blks = nb;
        b->cap       = new_cap;
    }
    uint32_t *dst = b->heap_blks ? b->heap_blks : b->inline_blks;
    dst[b->count++] = block;
}

static void ext2_free_batch_finish(ext2_free_batch_t *b)
{
    if (!b || !b->fs || b->count == 0) {
        ext2_free_batch_discard(b);
        return;
    }

    ext2_fs_t *fs = b->fs;
    uint32_t *blks = b->heap_blks ? b->heap_blks : b->inline_blks;
    uint32_t n = b->count;

    /* Shell-sort ascending so blocks cluster by group and duplicates collapse. */
    for (uint32_t gap = n / 2u; gap > 0; gap /= 2u) {
        for (uint32_t i = gap; i < n; i++) {
            uint32_t tmp = blks[i];
            uint32_t j = i;
            while (j >= gap && blks[j - gap] > tmp) {
                blks[j] = blks[j - gap];
                j -= gap;
            }
            blks[j] = tmp;
        }
    }

    uint8_t *bitmap_buf = kmalloc(4096);
    if (!bitmap_buf) {
        /* Safe leak on OOM rather than partial inconsistent bitmap writes. */
        ext2_free_batch_discard(b);
        return;
    }

    uint32_t cur_group = UINT32_MAX;
    bool bitmap_dirty  = false;
    bool sb_dirty      = false;

    for (uint32_t i = 0; i < n; i++) {
        uint32_t block = blks[i];
        if (block == 0 || (i > 0 && block == blks[i - 1]))
            continue;

        uint32_t group = block / fs->blocks_per_group;
        if (group >= fs->num_block_groups)
            continue;

        if (group != cur_group) {
            if (bitmap_dirty && cur_group < fs->num_block_groups) {
                uint32_t prev_bmp = fs->bgdesc_table[cur_group].bg_block_bitmap;
                ext2_write_block(fs, prev_bmp, bitmap_buf);
                bitmap_dirty = false;
            }
            uint32_t bitmap_block = fs->bgdesc_table[group].bg_block_bitmap;
            if (ext2_read_block(fs, bitmap_block, bitmap_buf) != 0) {
                cur_group = UINT32_MAX;
                continue;
            }
            cur_group = group;
        }

        uint32_t index    = block % fs->blocks_per_group;
        uint32_t byte_idx = index / 8u;
        uint32_t bit      = index % 8u;
        uint8_t  mask     = (uint8_t)(1u << bit);

        if (bitmap_buf[byte_idx] & mask) {
            bitmap_buf[byte_idx] &= (uint8_t)~mask;
            bitmap_dirty = true;
            fs->bgdesc_table[group].bg_free_blocks_count++;
            fs->sb_raw.s_free_blocks_count++;
            sb_dirty = true;
        }
    }

    if (bitmap_dirty && cur_group < fs->num_block_groups) {
        uint32_t prev_bmp = fs->bgdesc_table[cur_group].bg_block_bitmap;
        ext2_write_block(fs, prev_bmp, bitmap_buf);
    }
    if (sb_dirty) {
        ext2_write_superblock(fs);
    }

    kfree(bitmap_buf);
    ext2_free_batch_discard(b);
}

static inline void ext2_free_block_maybe_batched(ext2_fs_t *fs,
                                                 ext2_free_batch_t *batch,
                                                 uint32_t block)
{
    if (batch)
        ext2_free_batch_add(batch, block);
    else
        free_block(fs, block);
}

static void ext2_free_tree_batched(ext2_fs_t *fs, uint32_t tbl,
                                   uint32_t depth, ext2_free_batch_t *batch);

// ── Allocate and initialize an inode ────────────────────
// Returns inode number or 0 on failure.
static __attribute__((noinline)) uint32_t alloc_inode(ext2_fs_t *fs, uint16_t mode)
{
    for (uint32_t g = 0; g < fs->num_block_groups; g++) {
        if (fs->bgdesc_table[g].bg_free_inodes_count == 0)
            continue;

        uint32_t bitmap_block = fs->bgdesc_table[g].bg_inode_bitmap;
        uint8_t *buf = kmalloc(4096);
        if (!buf) return 0;
        if (ext2_read_block(fs, bitmap_block, buf) != 0) {
            kfree(buf);
            continue;
        }

        uint32_t inodes_in_group = fs->inodes_per_group;
        uint32_t bit_count = inodes_in_group;
        if (bit_count > fs->block_size * 8)
            bit_count = fs->block_size * 8;

        for (uint32_t byte_idx = 0; byte_idx < bit_count / 8; byte_idx++) {
            if (buf[byte_idx] == 0xFF) continue;
            for (int bit = 0; bit < 8; bit++) {
                if (!(buf[byte_idx] & (1u << bit))) {
                    buf[byte_idx] |= (1u << bit);
                    uint32_t ino = g * inodes_in_group + byte_idx * 8 + bit + 1;

                    ext2_write_block(fs, bitmap_block, buf);
                    kfree(buf);

                    fs->bgdesc_table[g].bg_free_inodes_count--;
                    fs->sb_raw.s_free_inodes_count--;
                    ext2_write_superblock(fs);

                    ext2_inode_t inode;
                    memset(&inode, 0, sizeof(inode));
                    inode.i_mode       = mode;
                    inode.i_links_count = 1;
                    inode.i_blocks      = 0;
                    inode.i_size        = 0;
                    inode.i_atime = 0;
                    inode.i_ctime = 0;
                    inode.i_mtime = 0;

                    ext2_write_inode(fs, ino, &inode);
                    return ino;
                }
            }
        }
        kfree(buf);
    }
    return 0;
}

// ── Free an inode ──────────────────────────────────────
// Returns a representative epoch timestamp for a deleted inode.  e2fsck
// rejects deleted inodes with i_dtime == 0, and also misreads very small
// values as orphan-chain pointers, so fall back to a fixed past date when
// the kernel wall clock is not anchored by an RTC.
static uint32_t ext2_deleted_dtime(void)
{
#ifndef OS01_HOST_TEST
    uint64_t sec = timekeeping_real_ns() / 1000000000ULL;
    if (sec >= 946684800ULL && sec <= 0xFFFFFFFFULL)
        return (uint32_t)sec;
#endif
    return 1700000000U;
}

static __attribute__((noinline)) void free_inode(ext2_fs_t *fs, uint32_t ino)
{
    if (ino == 0) return;

    uint32_t group = (ino - 1) / fs->inodes_per_group;
    if (group >= fs->num_block_groups) return;

    // Preserve the deleted inode as an all-zero slot except for a valid
    // nonzero dtime and zero link count; e2fsck treats bitmap-cleared
    // inode slots with stale fields as filesystem corruption otherwise.
    ext2_inode_t inode;
    if (ext2_read_inode(fs, ino, &inode) == 0) {
        inode.i_links_count = 0;
        inode.i_blocks = 0;
        inode.i_size = 0;
        memset(inode.i_block, 0, sizeof(inode.i_block));
        inode.i_file_acl = 0;
        inode.i_dir_acl = 0;
        inode.i_dtime = ext2_deleted_dtime();
        ext2_write_inode(fs, ino, &inode);
    }

    uint32_t index = (ino - 1) % fs->inodes_per_group;
    uint32_t byte_idx = index / 8;
    uint32_t bit      = index % 8;

    uint32_t bitmap_block = fs->bgdesc_table[group].bg_inode_bitmap;
    uint8_t *buf = kmalloc(4096);
    if (!buf) return;
    if (ext2_read_block(fs, bitmap_block, buf) != 0) {
        kfree(buf);
        return;
    }

    buf[byte_idx] &= ~(1u << bit);
    ext2_write_block(fs, bitmap_block, buf);
    kfree(buf);

    fs->bgdesc_table[group].bg_free_inodes_count++;
    fs->sb_raw.s_free_inodes_count++;
    ext2_write_superblock(fs);
}

// ── ext2 orphan reclamation helpers (Spec §5.2.2, §5.2.3) ───
static void ext2_mark_orphan_locked(ext2_fs_t *fs, uint32_t ino)
{
    if (!fs || ino == 0) return;
    for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
        if (fs->orphans[i].ino == ino && fs->orphans[i].state != 0) return;
    }
    for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
        if (fs->orphans[i].state == 0) {
            fs->orphans[i].ino = ino;
            fs->orphans[i].state = 1; // orphaned_pending
            return;
        }
    }
}

static bool ext2_is_orphan_locked(ext2_fs_t *fs, uint32_t ino)
{
    if (!fs || ino == 0) return false;
    for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
        if (fs->orphans[i].ino == ino && fs->orphans[i].state == 1) return true;
    }
    return false;
}

static bool ext2_claim_orphan_reclaim_locked(ext2_fs_t *fs, uint32_t ino)
{
    if (!fs || ino == 0) return false;
    for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
        if (fs->orphans[i].ino == ino) {
            if (fs->orphans[i].state == 1) {
                fs->orphans[i].state = 2; // reclaiming
                return true;
            }
            return false;
        }
    }
    return false;
}

static void ext2_clear_orphan_locked(ext2_fs_t *fs, uint32_t ino)
{
    if (!fs || ino == 0) return;
    for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
        if (fs->orphans[i].ino == ino) {
            fs->orphans[i].ino = 0;
            fs->orphans[i].state = 0;
            return;
        }
    }
}

static int ext2_reclaim_orphan_inode_locked(ext2_fs_t *fs, uint32_t target_ino)
{
    if (!fs || target_ino == 0) return -EINVAL;
    ext2_inode_t inode;
    if (ext2_read_inode(fs, target_ino, &inode) != 0) {
        for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
            if (fs->orphans[i].ino == target_ino && fs->orphans[i].state == 2) {
                fs->orphans[i].state = 1;
                break;
            }
        }
        return -EIO;
    }

    ext2_free_batch_t batch;
    ext2_free_batch_init(&batch, fs);

    if ((inode.i_mode & EXT2_S_IFMT) == EXT2_S_IFLNK) {
        if (inode.i_blocks > 0 && inode.i_block[0] != 0) {
            ext2_free_batch_add(&batch, inode.i_block[0]);
            inode.i_block[0] = 0;
        }
    } else {
        for (int i = 0; i < 12; i++) {
            if (inode.i_block[i] != 0) {
                ext2_free_batch_add(&batch, inode.i_block[i]);
                inode.i_block[i] = 0;
            }
        }
        if (inode.i_block[12] != 0) {
            uint32_t ptrs_per_block = fs->block_size / sizeof(uint32_t);
            uint32_t *indirect = kmalloc(4096);
            if (!indirect) {
                if (ext2_write_inode(fs, target_ino, &inode) == 0 &&
                    ext2_write_barrier(fs) == 0) {
                    ext2_free_batch_finish(&batch);
                } else {
                    ext2_free_batch_discard(&batch);
                }
                for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
                    if (fs->orphans[i].ino == target_ino && fs->orphans[i].state == 2) {
                        fs->orphans[i].state = 1;
                        break;
                    }
                }
                return -ENOMEM;
            }
            if (ext2_read_block(fs, inode.i_block[12], indirect) != 0) {
                kfree(indirect);
                if (ext2_write_inode(fs, target_ino, &inode) == 0 &&
                    ext2_write_barrier(fs) == 0) {
                    ext2_free_batch_finish(&batch);
                } else {
                    ext2_free_batch_discard(&batch);
                }
                for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
                    if (fs->orphans[i].ino == target_ino && fs->orphans[i].state == 2) {
                        fs->orphans[i].state = 1;
                        break;
                    }
                }
                return -EIO;
            }
            for (uint32_t i = 0; i < ptrs_per_block; i++) {
                if (indirect[i] != 0) ext2_free_batch_add(&batch, indirect[i]);
            }
            kfree(indirect);
            ext2_free_batch_add(&batch, inode.i_block[12]);
            inode.i_block[12] = 0;
        }
        // Double indirect (block 13) and triple indirect (block 14):
        // the whole chain below them is released as well, so a file
        // whose tail lives past the single-indirect range does not leak
        // its blocks when the inode is reclaimed.
        if (inode.i_block[13] != 0) {
            ext2_free_tree_batched(fs, inode.i_block[13], 2, &batch);
            inode.i_block[13] = 0;
        }
        if (inode.i_block[14] != 0) {
            ext2_free_tree_batched(fs, inode.i_block[14], 3, &batch);
            inode.i_block[14] = 0;
        }
    }

    inode.i_blocks = 0;
    inode.i_size = 0;
    if (ext2_write_inode(fs, target_ino, &inode) != 0 ||
        ext2_write_barrier(fs) != 0) {
        ext2_free_batch_discard(&batch);
        for (int i = 0; i < EXT2_MAX_ORPHANS; i++) {
            if (fs->orphans[i].ino == target_ino && fs->orphans[i].state == 2) {
                fs->orphans[i].state = 1;
                break;
            }
        }
        return -EIO;
    }

    ext2_free_batch_finish(&batch);
    free_inode(fs, target_ino);
    ext2_clear_orphan_locked(fs, target_ino);

#ifdef OS01_HOST_TEST
    fs->test_reclaim_count++;
#endif
    return 0;
}

// ── Indirect index tables ─────────────────────────────────────
//
// An ext2 index table is one block holding `ptrs_per_block` block
// numbers (1024 with 4 KiB blocks).  A file's blocks live in a chain
// of such tables:
//
//   i_block[0..11]   direct          -> data block
//   i_block[12]      single indirect -> data block
//   i_block[13]      double indirect -> single table -> data block
//   i_block[14]      triple indirect -> double table -> single table -> data block
//
// The logical-block ranges that follow from that (4 KiB blocks):
//
//   direct             logical        0 ..         11
//   single indirect    logical       12 ..       1035
//   double indirect    logical     1036 ..    1048579
//   triple indirect    logical  1048580 .. 1073741823
//
// Every level is walked with the same helpers below, so the read, the
// allocating write and the free path cannot drift apart.
//
// A freshly allocated index table must be zero-filled on disk BEFORE it
// is referenced: an uninitialised table would read back as garbage
// pointers.  alloc_block() already hands out a zero-filled block, so
// the allocating path can use it directly.

// Read entry `idx` of the index table `tbl`.  Returns 0 for a hole or
// when the table cannot be read.
static __attribute__((noinline)) uint32_t ext2_table_read(ext2_fs_t *fs, uint32_t tbl,
                                uint32_t idx)
{
    uint32_t *buf = kmalloc(4096);
    if (!buf) return 0;
    uint32_t result = 0;
    if (ext2_read_block(fs, tbl, buf) == 0)
        result = buf[idx];
    kfree(buf);
    return result;
}

// Return entry `idx` of the index table `tbl`, allocating a zeroed
// block for it when the entry is empty and `create` is set.  `*created`
// reports whether a block was allocated — the caller accounts it in
// inode->i_blocks.
static __attribute__((noinline)) uint32_t ext2_table_entry(ext2_fs_t *fs, uint32_t tbl,
                                uint32_t idx, bool create, bool parent_is_live,
                                bool *created)
{
    uint32_t *buf = kmalloc(4096);
    if (!buf) return 0;
    uint32_t result = 0;
    if (ext2_read_block(fs, tbl, buf) == 0) {
        result = buf[idx];
        if (result == 0 && create) {
            result = alloc_block(fs);
            if (result != 0) {
                if (parent_is_live && ext2_write_barrier(fs) != 0) {
                    free_block(fs, result);
                    kfree(buf);
                    return 0;
                }
                buf[idx] = result;
                if (ext2_write_block(fs, tbl, buf) != 0) {
                    free_block(fs, result);
                    kfree(buf);
                    return 0;
                }
                if (created) *created = true;
            }
        }
    }
    kfree(buf);
    return result;
}

// ── Map logical block → physical (direct + single + double + triple indirect) ─
static __attribute__((noinline)) uint32_t ext2_bmap(ext2_fs_t *fs, ext2_inode_t *inode,
                          uint32_t logical_block)
{
    if (logical_block < 12)
        return inode->i_block[logical_block];

    uint32_t ptrs_per_block = fs->block_size / sizeof(uint32_t);
    uint64_t single_end = 12 + (uint64_t)ptrs_per_block;

    if (logical_block < single_end) {
        uint32_t indirect_blk = inode->i_block[12];
        if (indirect_blk == 0) return 0;

        uint32_t *indirect = kmalloc(4096);
        if (!indirect) return 0;  // uint32_t: 0 = failure
        uint32_t result = 0;
        if (ext2_read_block(fs, indirect_blk, indirect) == 0)
            result = indirect[logical_block - 12];
        kfree(indirect);
        return result;
    }

    // Double indirect (block 13): the table's entries are single-indirect
    // tables, each of which points at a data block.
    uint64_t double_end = single_end + (uint64_t)ptrs_per_block * ptrs_per_block;
    if (logical_block < double_end) {
        uint32_t dind_blk = inode->i_block[13];
        if (dind_blk == 0) return 0;

        uint32_t off = (uint32_t)(logical_block - single_end);
        uint32_t l1 = off / ptrs_per_block;
        uint32_t l2 = off % ptrs_per_block;

        uint32_t ind_blk = ext2_table_read(fs, dind_blk, l1);
        if (ind_blk == 0) return 0;
        return ext2_table_read(fs, ind_blk, l2);
    }

    // Triple indirect (block 14): the table's entries are double-indirect
    // tables, each of which points at a single-indirect table.
    uint64_t triple_end = double_end +
                          (uint64_t)ptrs_per_block * ptrs_per_block * ptrs_per_block;
    if (logical_block < triple_end) {
        uint32_t tind_blk = inode->i_block[14];
        if (tind_blk == 0) return 0;

        uint64_t off = logical_block - double_end;
        uint32_t l1 = (uint32_t)(off / ((uint64_t)ptrs_per_block * ptrs_per_block));
        uint32_t l2 = (uint32_t)((off / ptrs_per_block) % ptrs_per_block);
        uint32_t l3 = (uint32_t)(off % ptrs_per_block);

        uint32_t dind_blk = ext2_table_read(fs, tind_blk, l1);
        if (dind_blk == 0) return 0;
        uint32_t ind_blk = ext2_table_read(fs, dind_blk, l2);
        if (ind_blk == 0) return 0;
        return ext2_table_read(fs, ind_blk, l3);
    }

    return 0;  // beyond the ext2 32-bit logical-block space
}

// ── Map logical block → physical (allocating variant) ──
// Like ext2_bmap but allocates blocks as needed.  Only modifies
// the in-memory inode; caller must call ext2_write_inode to persist.
static __attribute__((noinline)) uint32_t ext2_bmap_alloc(ext2_fs_t *fs, ext2_inode_t *inode,
                                uint32_t logical_block)
{
    // Direct blocks (0–11)
    if (logical_block < 12) {
        if (inode->i_block[logical_block] != 0)
            return inode->i_block[logical_block];
        uint32_t phys = alloc_block(fs);
        if (phys == 0) return 0;
        inode->i_block[logical_block] = phys;
        inode->i_blocks += fs->block_size / 512;
        return phys;
    }

    // Single indirect (block 12)
    uint32_t ptrs_per_block = fs->block_size / sizeof(uint32_t);
    uint64_t single_end = 12 + (uint64_t)ptrs_per_block;
    if (logical_block < single_end) {
        bool ind_was_live = (inode->i_block[12] != 0);
        if (!ind_was_live) {
            uint32_t indirect_blk = alloc_block(fs);
            if (indirect_blk == 0) return 0;
            inode->i_block[12] = indirect_blk;
            inode->i_blocks += fs->block_size / 512;
        }

        uint32_t *indirect = kmalloc(4096);
        if (!indirect) return 0;

        if (ext2_read_block(fs, inode->i_block[12], indirect) != 0) {
            kfree(indirect);
            return 0;
        }

        uint32_t idx = logical_block - 12;
        if (indirect[idx] == 0) {
            uint32_t data_blk = alloc_block(fs);
            if (data_blk == 0) { kfree(indirect); return 0; }
            if (ind_was_live && ext2_write_barrier(fs) != 0) {
                free_block(fs, data_blk);
                kfree(indirect);
                return 0;
            }
            indirect[idx] = data_blk;
            if (ext2_write_block(fs, inode->i_block[12], indirect) != 0) {
                free_block(fs, data_blk);
                kfree(indirect);
                return 0;
            }
            inode->i_blocks += fs->block_size / 512;
        }
        uint32_t result = indirect[idx];
        kfree(indirect);
        return result;
    }

    // Double indirect (block 13): the table's entries are single-indirect
    // tables, each of which points at a data block.
    uint64_t double_end = single_end + (uint64_t)ptrs_per_block * ptrs_per_block;
    if (logical_block < double_end) {
        bool dind_was_live = (inode->i_block[13] != 0);
        if (!dind_was_live) {
            uint32_t dind_blk = alloc_block(fs);
            if (dind_blk == 0) return 0;
            inode->i_block[13] = dind_blk;
            inode->i_blocks += fs->block_size / 512;
        }

        uint32_t off = (uint32_t)(logical_block - single_end);
        uint32_t l1 = off / ptrs_per_block;
        uint32_t l2 = off % ptrs_per_block;

        bool table_created = false;
        uint32_t ind_blk = ext2_table_entry(fs, inode->i_block[13], l1, true,
                                            dind_was_live, &table_created);
        if (ind_blk == 0) return 0;
        if (table_created) inode->i_blocks += fs->block_size / 512;

        bool ind_was_live = dind_was_live && !table_created;
        bool data_created = false;
        uint32_t result = ext2_table_entry(fs, ind_blk, l2, true,
                                           ind_was_live, &data_created);
        if (result == 0) return 0;
        if (data_created) inode->i_blocks += fs->block_size / 512;
        return result;
    }

    // Triple indirect (block 14): the table's entries are double-indirect
    // tables, each of which points at a single-indirect table.
    uint64_t triple_end = double_end +
                          (uint64_t)ptrs_per_block * ptrs_per_block * ptrs_per_block;
    if (logical_block < triple_end) {
        bool tind_was_live = (inode->i_block[14] != 0);
        if (!tind_was_live) {
            uint32_t tind_blk = alloc_block(fs);
            if (tind_blk == 0) return 0;
            inode->i_block[14] = tind_blk;
            inode->i_blocks += fs->block_size / 512;
        }

        uint64_t off = logical_block - double_end;
        uint32_t l1 = (uint32_t)(off / ((uint64_t)ptrs_per_block * ptrs_per_block));
        uint32_t l2 = (uint32_t)((off / ptrs_per_block) % ptrs_per_block);
        uint32_t l3 = (uint32_t)(off % ptrs_per_block);

        bool c1 = false, c2 = false, c3 = false;
        uint32_t dind_blk = ext2_table_entry(fs, inode->i_block[14], l1, true,
                                             tind_was_live, &c1);
        if (dind_blk == 0) return 0;
        if (c1) inode->i_blocks += fs->block_size / 512;

        bool dind_was_live = tind_was_live && !c1;
        uint32_t ind_blk = ext2_table_entry(fs, dind_blk, l2, true,
                                            dind_was_live, &c2);
        if (ind_blk == 0) return 0;
        if (c2) inode->i_blocks += fs->block_size / 512;

        bool ind_was_live = dind_was_live && !c2;
        uint32_t result = ext2_table_entry(fs, ind_blk, l3, true,
                                           ind_was_live, &c3);
        if (result == 0) return 0;
        if (c3) inode->i_blocks += fs->block_size / 512;
        return result;
    }

    return 0;  // beyond the ext2 32-bit logical-block space
}

// ── Free one logical block's mapping ────────────────────────────
//
// `tables[i]` is the index table at level i (level 0 = the table
// named by i_block[12]/[13]/[14]) and `path[i]` the entry index inside
// it; `depth` is the number of levels the chain spans.  The data block
// is freed and every pointer along the way is cleared.  An index table
// that becomes empty is freed too.
//
// `*removed` reports whether a data block was actually freed.
// The return value reports whether the LEVEL-0 table is now empty —
// the caller then frees it and clears the inode entry that named it.
static __attribute__((noinline)) bool ext2_free_chain(ext2_fs_t *fs, ext2_inode_t *inode,
                                uint32_t *tables, uint32_t *path, uint32_t depth,
                                bool *removed, ext2_free_batch_t *batch)
{
    uint32_t ptrs_per_block = fs->block_size / sizeof(uint32_t);
    uint32_t *buf = kmalloc(4096);
    if (!buf) return false;

    bool empty = true;
    if (ext2_read_block(fs, tables[0], buf) == 0) {
        uint32_t child = buf[path[0]];
        if (child != 0) {
            if (depth == 1) {
                ext2_free_block_maybe_batched(fs, batch, child);
                buf[path[0]] = 0;
                if (removed) *removed = true;
            } else {
                tables[1] = child;
                bool inner_removed = false;
                if (ext2_free_chain(fs, inode, tables + 1, path + 1, depth - 1,
                                    &inner_removed, batch)) {
                    /* the nested table is empty now — release it */
                    ext2_free_block_maybe_batched(fs, batch, child);
                    buf[path[0]] = 0;
                    if (inode)
                        inode->i_blocks -= fs->block_size / 512;
                }
                if (inner_removed && removed) *removed = true;
            }
        }
        for (uint32_t k = 0; k < ptrs_per_block; k++) {
            if (buf[k] != 0) { empty = false; break; }
        }
        ext2_write_block(fs, tables[0], buf);
    }
    kfree(buf);
    return empty;
}

// Remove the mapping of one logical block: free the data block it
// pointed at and clear the pointer.  Returns true when a mapping was
// removed.
static __attribute__((noinline)) bool ext2_bmap_free_batched(ext2_fs_t *fs,
                                ext2_inode_t *inode, uint32_t logical_block,
                                ext2_free_batch_t *batch)
{
    if (logical_block < 12) {
        if (inode->i_block[logical_block] == 0) return false;
        ext2_free_block_maybe_batched(fs, batch, inode->i_block[logical_block]);
        inode->i_block[logical_block] = 0;
        return true;
    }

    uint32_t ptrs_per_block = fs->block_size / sizeof(uint32_t);
    uint64_t single_end = 12 + (uint64_t)ptrs_per_block;
    uint64_t double_end = single_end + (uint64_t)ptrs_per_block * ptrs_per_block;
    uint64_t triple_end = double_end +
                          (uint64_t)ptrs_per_block * ptrs_per_block * ptrs_per_block;

    uint32_t tables[3] = {0, 0, 0};
    uint32_t path[3] = {0, 0, 0};
    uint32_t depth;

    if (logical_block < single_end) {
        tables[0] = inode->i_block[12];
        path[0] = logical_block - 12;
        depth = 1;
    } else if (logical_block < double_end) {
        tables[0] = inode->i_block[13];
        path[0] = (uint32_t)((logical_block - single_end) / ptrs_per_block);
        path[1] = (uint32_t)((logical_block - single_end) % ptrs_per_block);
        depth = 2;
    } else if (logical_block < triple_end) {
        uint64_t off = logical_block - double_end;
        tables[0] = inode->i_block[14];
        path[0] = (uint32_t)(off / ((uint64_t)ptrs_per_block * ptrs_per_block));
        path[1] = (uint32_t)((off / ptrs_per_block) % ptrs_per_block);
        path[2] = (uint32_t)(off % ptrs_per_block);
        depth = 3;
    } else {
        return false;
    }

    if (tables[0] == 0) return false;

    bool removed = false;
    bool empty = ext2_free_chain(fs, inode, tables, path, depth, &removed, batch);
    if (!removed) return false;

    /* The level-0 table is empty: release it and clear the inode entry. */
    if (empty) {
        ext2_free_block_maybe_batched(fs, batch, tables[0]);
        if (depth == 1) {
            inode->i_block[12] = 0;
        } else if (depth == 2) {
            inode->i_block[13] = 0;
        } else {
            inode->i_block[14] = 0;
        }
        inode->i_blocks -= fs->block_size / 512;
    }
    return true;
}

// Free every data block reachable through an index chain and then the
// chain's own tables.  `tbl` is the outermost table and `depth` the
// number of table levels below it (1 = single, 2 = double, 3 = triple).
static __attribute__((noinline)) void ext2_free_tree_batched(ext2_fs_t *fs,
                                uint32_t tbl, uint32_t depth,
                                ext2_free_batch_t *batch)
{
    if (tbl == 0) return;
    uint32_t ptrs_per_block = fs->block_size / sizeof(uint32_t);
    uint32_t *buf = kmalloc(4096);
    if (!buf) {
        /* Without a buffer the children cannot be enumerated: release
         * the table itself and leak its children rather than risk a
         * double free. */
        ext2_free_block_maybe_batched(fs, batch, tbl);
        return;
    }
    if (ext2_read_block(fs, tbl, buf) == 0) {
        for (uint32_t i = 0; i < ptrs_per_block; i++) {
            uint32_t child = buf[i];
            if (child == 0) continue;
            if (depth <= 1) ext2_free_block_maybe_batched(fs, batch, child);
            else ext2_free_tree_batched(fs, child, depth - 1, batch);
        }
    }
    kfree(buf);
    ext2_free_block_maybe_batched(fs, batch, tbl);
}

// ── Find a directory entry by name ──────────────────────
static __attribute__((noinline)) int ext2_find_dirent(ext2_fs_t *fs, uint32_t dir_ino, const char *name,
                            uint32_t *out_ino, uint8_t *out_file_type,
                            uint32_t *out_block, uint32_t *out_off)
{
    ext2_inode_t dir_inode;
    if (ext2_read_inode(fs, dir_ino, &dir_inode) != 0)
        return -EIO;
    if (!(dir_inode.i_mode & EXT2_S_IFDIR))
        return -ENOTDIR;

    size_t name_len = strlen(name);
    uint8_t *block_data = kmalloc(4096);
    if (!block_data) return -ENOMEM;
    int rc = -ENOENT;

    for (uint32_t blk_idx = 0; ; blk_idx++) {
        uint32_t phys = ext2_bmap(fs, &dir_inode, blk_idx);
        if (phys == 0) goto out;
        if (ext2_read_block(fs, phys, block_data) != 0) goto out;

        uint32_t off = 0;
        while (off < fs->block_size) {
            ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
            if (de->rec_len == 0) break;

            if (de->inode != 0 &&
                de->name_len == name_len &&
                memcmp(de->name, name, name_len) == 0) {
                *out_ino       = de->inode;
                *out_file_type = de->file_type;
                *out_block     = phys;
                *out_off       = off;
                rc = 0;
                goto out;
            }
            off += de->rec_len;
        }
    }

out:
    kfree(block_data);
    return rc;
}

// ── Add a directory entry ───────────────────────────────
#define ALIGN4(x) (((x) + 3) & ~3u)

static __attribute__((noinline)) int dirent_add(ext2_fs_t *fs, uint32_t dir_ino, const char *name,
                      uint32_t new_ino, uint8_t file_type)
{
    size_t name_len = strlen(name);
    uint32_t new_len = ALIGN4(sizeof(ext2_dirent_t) + name_len);

    ext2_inode_t dir_inode;
    if (ext2_read_inode(fs, dir_ino, &dir_inode) != 0)
        return -EIO;

    uint32_t logical_block = 0;
    uint8_t *block_data = kmalloc(4096);
    if (!block_data) return -ENOMEM;

    for (;; logical_block++) {
        uint32_t phys = ext2_bmap(fs, &dir_inode, logical_block);
        if (phys == 0) {
            uint32_t new_blk = alloc_block(fs);
            if (new_blk == 0) { kfree(block_data); return -ENOSPC; }
            if (logical_block < 12) {
                dir_inode.i_block[logical_block] = new_blk;
            } else {
                // Directory > 12 blocks (48 KB with 4 KB blocks):
                // single indirect not implemented for directories.
                // Real-world directories with > ~1000 entries would hit this.
                // Documented in spec §10: double/triple indirect unsupported.
                free_block(fs, new_blk);
                { kfree(block_data); return -ENOSPC; }
            }
            dir_inode.i_blocks += fs->block_size / 512;
            dir_inode.i_size += fs->block_size;

            memset(block_data, 0, fs->block_size);
            ext2_dirent_t *de = (ext2_dirent_t *)block_data;
            de->inode    = new_ino;
            de->rec_len  = fs->block_size;
            de->name_len = (uint8_t)name_len;
            de->file_type = file_type;
            memcpy(de->name, name, name_len);

            if (ext2_write_block(fs, new_blk, block_data) != 0 ||
                ext2_write_barrier(fs) != 0) {
                free_block(fs, new_blk);
                kfree(block_data);
                return -EIO;
            }
            dir_inode.i_mtime = 0;
            if (ext2_write_inode(fs, dir_ino, &dir_inode) != 0) {
                free_block(fs, new_blk);
                kfree(block_data);
                return -EIO;
            }
            kfree(block_data);
            return 0;
        }

        if (ext2_read_block(fs, phys, block_data) != 0)
            { kfree(block_data); return -EIO; }

        uint32_t off = 0;
        while (off < fs->block_size) {
            ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
            if (de->rec_len == 0) break;

            uint32_t occupied = ALIGN4(sizeof(ext2_dirent_t) + de->name_len);
            if (de->inode == 0) {
                // Deleted entry — check if rec_len covers enough space
                if (de->rec_len >= new_len) {
                    bool did_split = false;
                    if (de->rec_len - new_len >= (uint32_t)(sizeof(ext2_dirent_t) + 4)) {
                        // Split: truncate this entry to new_len, create
                        // a remainder deleted placeholder after it
                        ext2_dirent_t *rem = (ext2_dirent_t *)(block_data + off + new_len);
                        rem->inode = 0;
                        rem->rec_len = de->rec_len - new_len;
                        rem->name_len = 0;
                        rem->file_type = 0;
                        de->rec_len = new_len;
                        did_split = true;
                    }
                    // else: no split — keep original rec_len so the next
                    // entry remains reachable via the original rec_len chain.
                    de->inode     = new_ino;
                    de->name_len  = (uint8_t)name_len;
                    de->file_type = file_type;
                    memcpy(de->name, name, name_len);

                    uint32_t low_sec = off / 512u;
                    uint32_t end_off = did_split
                        ? (off + new_len + (uint32_t)sizeof(ext2_dirent_t) - 1u)
                        : (off + (uint32_t)sizeof(ext2_dirent_t) + (uint32_t)name_len - 1u);
                    uint32_t high_sec = end_off / 512u;
                    int wrc;
                    if (high_sec > low_sec) {
                        wrc = ext2_write_block_sectors(fs, phys, block_data,
                                                       low_sec + 1u, high_sec - low_sec);
                        if (wrc == 0)
                            wrc = ext2_write_barrier(fs);
                        if (wrc == 0)
                            wrc = ext2_write_block_sectors(fs, phys, block_data, low_sec, 1u);
                    } else {
                        wrc = ext2_write_block_sectors(fs, phys, block_data, low_sec, 1u);
                    }
                    if (wrc != 0) {
                        kfree(block_data);
                        return -EIO;
                    }
                    dir_inode.i_mtime = 0;
                    (void)ext2_write_inode(fs, dir_ino, &dir_inode);
                    kfree(block_data);
                    return 0;
                }
            } else if (de->rec_len - occupied >= new_len) {
                uint32_t old_rec_len = de->rec_len;
                de->rec_len = occupied;

                uint32_t new_off = off + occupied;
                ext2_dirent_t *new_de = (ext2_dirent_t *)(block_data + new_off);
                new_de->inode     = new_ino;
                new_de->rec_len   = old_rec_len - occupied;
                new_de->name_len  = (uint8_t)name_len;
                new_de->file_type = file_type;
                memcpy(new_de->name, name, name_len);

                uint32_t low_sec  = off / 512u;
                uint32_t high_sec = (new_off + new_len - 1u) / 512u;
                int wrc;
                if (high_sec > low_sec) {
                    wrc = ext2_write_block_sectors(fs, phys, block_data,
                                                   low_sec + 1u, high_sec - low_sec);
                    if (wrc == 0)
                        wrc = ext2_write_barrier(fs);
                    if (wrc == 0)
                        wrc = ext2_write_block_sectors(fs, phys, block_data, low_sec, 1u);
                } else {
                    wrc = ext2_write_block_sectors(fs, phys, block_data, low_sec, 1u);
                }
                if (wrc != 0) {
                    kfree(block_data);
                    return -EIO;
                }
                dir_inode.i_mtime = 0;
                (void)ext2_write_inode(fs, dir_ino, &dir_inode);
                kfree(block_data);
                return 0;
            }
            off += de->rec_len;
        }
    }
}

// ── Resolve dirent file_type with EXT2_FT_UNKNOWN fallback ─
static uint8_t ext2_resolve_file_type(ext2_fs_t *fs, uint32_t ino, uint8_t file_type)
{
    if (file_type != EXT2_FT_UNKNOWN)
        return file_type;
    ext2_inode_t inode;
    if (ext2_read_inode(fs, ino, &inode) != 0)
        return EXT2_FT_UNKNOWN;
    switch (inode.i_mode & EXT2_S_IFMT) {
    case EXT2_S_IFREG: return EXT2_FT_REG_FILE;
    case EXT2_S_IFDIR: return EXT2_FT_DIR;
    case EXT2_S_IFLNK: return EXT2_FT_SYMLINK;
    default:           return EXT2_FT_UNKNOWN;
    }
}

// ── Atomically replace an existing dirent's target inode ─
// Used by overwrite rename(). When inode and file_type straddle a 512 B
// sector boundary (off % 512 == 508) and file_type changes, transitions
// through EXT2_FT_UNKNOWN with barriers so no torn sector can pair the
// new inode with the old file_type (or vice versa).
static __attribute__((noinline)) int dirent_replace_inode(ext2_fs_t *fs, uint32_t dir_ino,
                                                          uint32_t block, uint32_t off,
                                                          uint32_t new_ino,
                                                          uint8_t new_file_type,
                                                          uint8_t old_file_type)
{
    uint8_t *block_data = kmalloc(4096);
    if (!block_data) return -ENOMEM;
    if (ext2_read_block(fs, block, block_data) != 0) {
        kfree(block_data);
        return -EIO;
    }

    ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
    uint32_t sec_ino = off / 512u;
    uint32_t sec_ft  = (off + 7u) / 512u;

    int wrc = 0;
    if (old_file_type != new_file_type && sec_ino != sec_ft) {
        de->file_type = EXT2_FT_UNKNOWN;
        wrc = ext2_write_block_sectors(fs, block, block_data, sec_ft, 1u);
        if (wrc == 0)
            wrc = ext2_write_barrier(fs);
        if (wrc == 0) {
            de->inode = new_ino;
            wrc = ext2_write_block_sectors(fs, block, block_data, sec_ino, 1u);
        }
        if (wrc == 0)
            wrc = ext2_write_barrier(fs);
        if (wrc == 0) {
            de->file_type = new_file_type;
            wrc = ext2_write_block_sectors(fs, block, block_data, sec_ft, 1u);
        }
    } else {
        de->inode     = new_ino;
        de->file_type = new_file_type;
        wrc = ext2_write_block_sectors(fs, block, block_data, sec_ino, 1u);
    }

    kfree(block_data);
    if (wrc != 0)
        return -EIO;

    ext2_inode_t dir_inode;
    if (ext2_read_inode(fs, dir_ino, &dir_inode) == 0) {
        dir_inode.i_mtime = 0;
        (void)ext2_write_inode(fs, dir_ino, &dir_inode);
    }
    return 0;
}

// ── Remove a directory entry ────────────────────────────
static __attribute__((noinline)) int dirent_del(ext2_fs_t *fs, uint32_t dir_ino, const char *name)
{
    uint32_t target_ino, block, off;
    uint8_t file_type;
    int ret = ext2_find_dirent(fs, dir_ino, name,
                               &target_ino, &file_type, &block, &off);
    if (ret != 0) return ret;

    uint8_t *block_data = kmalloc(4096);
    if (!block_data) return -ENOMEM;
    if (ext2_read_block(fs, block, block_data) != 0)
        { kfree(block_data); return -EIO; }

    ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
    de->inode = 0;

    // Merge rec_len into previous entry
    ext2_dirent_t *prev = NULL;
    for (uint32_t cur = 0; cur < off; ) {
        ext2_dirent_t *cur_de = (ext2_dirent_t *)(block_data + cur);
        if (cur_de->rec_len == 0) break;
        prev = cur_de;
        cur += cur_de->rec_len;
    }
    if (prev && prev != de) {
        prev->rec_len += de->rec_len;
    }

    if (ext2_write_block(fs, block, block_data) != 0) {
        kfree(block_data);
        return -EIO;
    }

    ext2_inode_t dir_inode;
    if (ext2_read_inode(fs, dir_ino, &dir_inode) == 0) {
        dir_inode.i_mtime = 0;
        (void)ext2_write_inode(fs, dir_ino, &dir_inode);
    }
    kfree(block_data);
    return 0;
}

// ── VFS read implementation ─────────────────────────────
static __attribute__((noinline)) int ext2_vfs_read(struct vfs_node *node, uint64_t offset,
                          uint64_t size, void *buffer)
{
    if (!node || !buffer || size == 0) return 0;
    uint32_t ino = ext2_node_ino(node);
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;

    ext2_lock(fs);

    ext2_inode_t inode;
    if (ext2_read_inode(fs, ino, &inode) != 0) {
        ext2_unlock(fs); return -1;
    }

    if (offset >= inode.i_size) { ext2_unlock(fs); return 0; }
    /* P2-7: avoid `offset + size` uint64_t overflow. The previous line
     * guarantees offset < inode.i_size (i_size is uint32_t, offset is
     * uint64_t — the comparison widens i_size and succeeds only when
     * offset is strictly smaller), so `inode.i_size - offset` is safe
     * and the comparison `size > inode.i_size - offset` is equivalent
     * to the old `offset + size > inode.i_size` for all in-bounds
     * offsets. For out-of-range offsets the old check could overflow
     * into a "false in-range" verdict and read past i_size; the new
     * check correctly rejects the read with a 0-byte result. */
    if (size > inode.i_size - offset)
        size = inode.i_size - offset;

    uint8_t *out = (uint8_t *)buffer;
    uint64_t remaining = size;
    uint64_t file_off = offset;

    uint8_t *block_buf = kmalloc(4096);
    if (!block_buf) { ext2_unlock(fs); return -ENOMEM; }

    while (remaining > 0) {
        uint32_t logical_block = (uint32_t)(file_off / fs->block_size);
        uint32_t block_off     = (uint32_t)(file_off % fs->block_size);

        uint32_t phys = ext2_bmap(fs, &inode, logical_block);
        if (phys == 0) {
            // Sparse hole within i_size — POSIX requires zero-fill, not -EIO.
            uint32_t chunk = (uint32_t)(fs->block_size - block_off);
            if (chunk > remaining) chunk = (uint32_t)remaining;
            memset(out, 0, chunk);
            out       += chunk;
            file_off  += chunk;
            remaining -= chunk;
            continue;
        }

        if (ext2_read_block(fs, phys, block_buf) != 0) {
            kfree(block_buf); ext2_unlock(fs); return -1;
        }

        uint32_t chunk = (uint32_t)(fs->block_size - block_off);
        if (chunk > remaining) chunk = (uint32_t)remaining;

        memcpy(out, block_buf + block_off, chunk);
        out       += chunk;
        file_off  += chunk;
        remaining -= chunk;
    }

    kfree(block_buf);
    ext2_unlock(fs);
    return (int)size;
}

// ── VFS write implementation ────────────────────────────
/* The write body with the filesystem lock ALREADY held and the inode
 * already read.  The append hook reuses it, so a plain write and an
 * append share the SAME serialization boundary. */
static int ext2_write_locked(ext2_fs_t *fs, struct vfs_node *node,
                              uint32_t ino, ext2_inode_t *inode,
                              uint64_t offset, uint64_t size, void *buffer)
{
    // Ensure blocks are allocated for the write range
    uint32_t first_blk = (uint32_t)(offset / fs->block_size);
    uint32_t last_blk  = (uint32_t)((offset + size - 1) / fs->block_size);
    uint32_t prev_blocks = inode->i_blocks;

    for (uint32_t lb = first_blk; lb <= last_blk; lb++) {
        if (ext2_bmap_alloc(fs, inode, lb) == 0) {
            return -ENOSPC;
        }
    }
    bool allocated = (inode->i_blocks > prev_blocks);

    // RMW per block (data blocks land before inode publishes new pointers/size)
    const uint8_t *src = (const uint8_t *)buffer;
    uint64_t remaining = size;
    uint64_t file_off  = offset;

    uint8_t *block_buf = kmalloc(4096);
    if (!block_buf) return -ENOMEM;

    int write_err = 0;
    uint32_t chunk_idx = 0;
    while (remaining > 0) {
        chunk_idx++;
#ifdef OS01_HOST_TEST
        if (s_ext2_test_fail_write_chunk != 0 &&
            chunk_idx == s_ext2_test_fail_write_chunk) {
            s_ext2_test_fail_write_chunk = 0;
            write_err = -EIO;
            break;
        }
#endif
        uint32_t logical_block = (uint32_t)(file_off / fs->block_size);
        uint32_t block_off     = (uint32_t)(file_off % fs->block_size);

        uint32_t phys = ext2_bmap(fs, inode, logical_block);
        if (phys == 0) { write_err = -EIO; break; }

        uint32_t chunk = fs->block_size - block_off;
        if (chunk > remaining) chunk = (uint32_t)remaining;

        if (block_off != 0 || chunk < fs->block_size) {
            if (ext2_read_block(fs, phys, block_buf) != 0) {
                write_err = -EIO; break;
            }
        }

        memcpy(block_buf + block_off, src, chunk);
        if (ext2_write_block(fs, phys, block_buf) != 0) {
            write_err = -EIO; break;
        }

        src        += chunk;
        file_off   += chunk;
        remaining  -= chunk;
    }

    kfree(block_buf);

    if (write_err != 0) {
        if (file_off > offset) {
            bool grew = (file_off > inode->i_size);
            if ((allocated || grew) && ext2_write_barrier(fs) != 0)
                return write_err;
            uint32_t old_size = inode->i_size;
            if (grew)
                inode->i_size = (uint32_t)file_off;
            inode->i_mtime = 0;
#ifdef OS01_HOST_TEST
            if (s_ext2_test_fail_write_inode) {
                s_ext2_test_fail_write_inode = false;
                inode->i_size = old_size;
                return write_err;
            }
#endif
            if (ext2_write_inode(fs, ino, inode) != 0) {
                inode->i_size = old_size;
                return write_err;
            }
            if ((uint64_t)inode->i_size > node->size)
                node->size = inode->i_size;
            if (node->mount) {
                /* Lock order: the filesystem lock is held, the active
                 * lock is taken inside it. */
                spin_lock(&node->mount->active_lock);
                vfs_active_nodes_sync_size_locked(node->mount, ino, inode->i_size, inode->i_mtime);
                spin_unlock(&node->mount->active_lock);
            }
        }
        return write_err;
    }

    bool grew = (offset + size > inode->i_size);
    if ((allocated || grew) && ext2_write_barrier(fs) != 0)
        return -EIO;

    // Update i_size if write extended the file
    uint32_t old_size = inode->i_size;
    if (grew)
        inode->i_size = (uint32_t)(offset + size);
    inode->i_mtime = 0;
#ifdef OS01_HOST_TEST
    if (s_ext2_test_fail_write_inode) {
        s_ext2_test_fail_write_inode = false;
        inode->i_size = old_size;
        return -EIO;
    }
#endif
    if (ext2_write_inode(fs, ino, inode) != 0) {
        inode->i_size = old_size;
        return -EIO;
    }
    if ((uint64_t)inode->i_size > node->size)
        node->size = inode->i_size;

    if (node->mount) {
        spin_lock(&node->mount->active_lock);
        vfs_active_nodes_sync_size_locked(node->mount, ino, inode->i_size, inode->i_mtime);
        spin_unlock(&node->mount->active_lock);
    }

    return (int)size;
}

// ── VFS write implementation ────────────────────────────
static __attribute__((noinline)) int ext2_vfs_write(struct vfs_node *node, uint64_t offset,
                           uint64_t size, void *buffer)
{
    if (!node || !buffer || size == 0) return 0;
    uint32_t ino = ext2_node_ino(node);
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;

    ext2_lock(fs);

    ext2_inode_t inode;
    if (ext2_read_inode(fs, ino, &inode) != 0) {
        ext2_unlock(fs); return -EIO;
    }

    // Reject extent-based inodes
    if (inode.i_flags & 0x00080000) {
        ext2_unlock(fs); return -EOPNOTSUPP;
    }

    int n = ext2_write_locked(fs, node, ino, &inode, offset, size, buffer);
    ext2_unlock(fs);
    return n;
}

/* Atomic append.  The real EOF is chosen INSIDE the filesystem lock, so
 * two appenders that opened the same file independently cannot pick the
 * same offset and overwrite each other.  The file's offset is advanced
 * to the end of the COMMITTED range before the lock is released. */
static int ext2_vfs_append(struct file *f, uint64_t size, const void *buffer)
{
    if (!f || !f->node || !buffer || size == 0) return -EINVAL;
    struct vfs_node *node = f->node;
    uint32_t ino = ext2_node_ino(node);
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;

    ext2_lock(fs);

    ext2_inode_t inode;
    if (ext2_read_inode(fs, ino, &inode) != 0) {
        ext2_unlock(fs); return -EIO;
    }
    if (inode.i_flags & 0x00080000) {
        ext2_unlock(fs); return -EOPNOTSUPP;
    }

    uint64_t offset = inode.i_size;          /* the real end of the file */
    int n = ext2_write_locked(fs, node, ino, &inode, offset, size, (void *)buffer);
    /* A commit of zero bytes leaves the offset alone. */
    if (n > 0) f->offset = offset + (uint64_t)n;
    ext2_unlock(fs);
    return n;
}

// ── VFS truncate implementation ─────────────────────────
static __attribute__((noinline)) int ext2_vfs_truncate(struct vfs_node *node, uint64_t new_size)
{
    if (!node) return -EINVAL;
    if (node->type != VFS_FILE) return -EISDIR;
    uint32_t ino = ext2_node_ino(node);
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;

    ext2_lock(fs);

    ext2_inode_t inode;
    if (ext2_read_inode(fs, ino, &inode) != 0) {
        ext2_unlock(fs); return -EIO;
    }

    if (inode.i_flags & 0x00080000) {
        ext2_unlock(fs); return -EOPNOTSUPP;
    }

    uint32_t old_blocks = (inode.i_size + fs->block_size - 1) / fs->block_size;
    uint32_t new_blocks = (uint32_t)((new_size + fs->block_size - 1) / fs->block_size);

    if (new_size > inode.i_size) {
        // Extend: allocate new blocks, barrier before inode publishes them
        uint32_t prev_blocks = inode.i_blocks;
        for (uint32_t lb = old_blocks; lb < new_blocks; lb++) {
            if (ext2_bmap_alloc(fs, &inode, lb) == 0) {
                ext2_unlock(fs); return -ENOSPC;
            }
        }
        if (inode.i_blocks > prev_blocks && ext2_write_barrier(fs) != 0) {
            ext2_unlock(fs); return -EIO;
        }
        inode.i_size = (uint32_t)new_size;
        inode.i_mtime = 0;
        if (ext2_write_inode(fs, ino, &inode) != 0) {
            ext2_unlock(fs); return -EIO;
        }
    } else if (new_size < inode.i_size) {
        // Shrink: if indirect blocks are involved, persist shrunk i_size first
        // so clearing indirect table entries cannot create zero holes under old_size.
        if (old_blocks > 12u) {
            inode.i_size = (uint32_t)new_size;
            inode.i_mtime = 0;
            if (ext2_write_inode(fs, ino, &inode) != 0 ||
                ext2_write_barrier(fs) != 0) {
                ext2_unlock(fs);
                return -EIO;
            }
        }

        ext2_free_batch_t batch;
        ext2_free_batch_init(&batch, fs);
        for (uint32_t lb = new_blocks; lb < old_blocks; lb++) {
            uint32_t phys = ext2_bmap(fs, &inode, lb);
            if (phys == 0) continue;

            if (!ext2_bmap_free_batched(fs, &inode, lb, &batch)) {
                ext2_free_batch_discard(&batch);
                ext2_unlock(fs);
                return -EIO;
            }
            inode.i_blocks -= fs->block_size / 512;
        }

        inode.i_size = (uint32_t)new_size;
        inode.i_mtime = 0;
        if (ext2_write_inode(fs, ino, &inode) != 0 ||
            (batch.count > 0 && ext2_write_barrier(fs) != 0)) {
            ext2_free_batch_discard(&batch);
            ext2_unlock(fs);
            return -EIO;
        }
        ext2_free_batch_finish(&batch);
    } else {
        inode.i_mtime = 0;
        if (ext2_write_inode(fs, ino, &inode) != 0) {
            ext2_unlock(fs); return -EIO;
        }
    }

    // Sync the VFS node's cached size — fstat() reads node->size
    node->size = new_size;

    if (node->mount) {
        spin_lock(&node->mount->active_lock);
        vfs_active_nodes_sync_size_locked(node->mount, ino, new_size, inode.i_mtime);
        spin_unlock(&node->mount->active_lock);
    }

    ext2_unlock(fs);
    return 0;
}

// ── VFS create (regular file) ──────────────────────────
static __attribute__((noinline)) int ext2_vfs_create(struct vfs_node *dir,
                                                     const char *name,
                                                     uint32_t mode,
                                                     struct vfs_node **out)
{
    if (out) *out = NULL;
    if (!out || !dir || !dir->mount || !name) return -EINVAL;
    if (dir->node_flags & VFS_NODE_ORPHANED) return -ENOENT;
    ext2_fs_t *fs = (ext2_fs_t *)dir->mount->fs_data;
    uint32_t create_mode = EXT2_S_IFREG | (mode & 07777u);

    // Pre-allocate vfs_node_t and name outside fs->lock
    vfs_node_t *node = calloc(1, sizeof(vfs_node_t));
    if (!node) return -ENOMEM;

    size_t nlen = strlen(name);
    if (nlen >= VFS_NAME_MAX) nlen = VFS_NAME_MAX - 1;
    node->name = strndup(name, nlen);
    if (!node->name) {
        kfree(node);
        return -ENOMEM;
    }

    ext2_lock(fs);

    uint32_t dir_ino = ext2_node_ino(dir);

    // Check for duplicate
    uint32_t dummy_ino, dummy_block, dummy_off;
    uint8_t dummy_type;
    if (ext2_find_dirent(fs, dir_ino, name, &dummy_ino, &dummy_type,
                         &dummy_block, &dummy_off) == 0) {
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EEXIST;
    }

    uint32_t new_ino = alloc_inode(fs, create_mode);
    if (new_ino == 0) {
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -ENOSPC;
    }

    if (ext2_write_barrier(fs) != 0 ||
        dirent_add(fs, dir_ino, name, new_ino, EXT2_FT_REG_FILE) != 0) {
        free_inode(fs, new_ino);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    node->type = VFS_FILE;
    node->mount = dir->mount;
    node->i_ops = dir->i_ops;
    node->f_ops = dir->f_ops;
    node->ino = new_ino;
    node->mode = create_mode;
    node->nlink = 1;
    node->parent = vfs_node_get(dir);
    node->fs_data = (void *)(uintptr_t)new_ino;
    node->size = 0;
    node->refcount = 1;

    vfs_active_node_register(node);

    ext2_unlock(fs);
    *out = node;
    return 0;
}

// ── VFS symlink (create) ───────────────────────────────
// Creates a symlink named `name` in `parent` whose target is `target`.
// Two on-disk forms:
//   - Fast symlink (tlen ≤ 60): target lives inline in inode.i_block[0..59],
//     i_blocks == 0, no data block allocated.
//   - Long symlink (tlen > 60):  target lives in a single data block pointed
//     to by i_block[0]; i_blocks == block_size/512.
// Rollback (v5 fix): every I/O step that can fail (read_inode, write_block,
// write_inode, dirent_add) frees the allocated inode and (if long) the
// allocated target block before returning the error. find_dirent non-ENOENT
// errors propagate without allocating anything.
// Holds fs->lock throughout.
static __attribute__((noinline)) int ext2_vfs_symlink(struct vfs_node *parent,
                             const char *name, const char *target)
{
    if (!parent || !parent->mount || !name || !target) return -EINVAL;
    if (parent->node_flags & VFS_NODE_ORPHANED) return -ENOENT;
    ext2_fs_t *fs = (ext2_fs_t *)parent->mount->fs_data;

    size_t tlen = strlen(target);
    if (tlen == 0) return -EINVAL;  // POSIX: empty target is invalid

    ext2_lock(fs);

    uint32_t parent_ino = ext2_node_ino(parent);

    // 1) Reject if name already exists. ext2_find_dirent returns 0 on match,
    //    -ENOENT when absent, or some other -errno on I/O / non-dir errors.
    //    Only -ENOENT proceeds to allocation; everything else is propagated.
    uint32_t existing_ino;
    uint8_t  existing_ft;
    uint32_t existing_blk, existing_off;
    int find_rc = ext2_symlink_fault_hit(EXT2_SYMLINK_TEST_FIND_DIRENT)
                      ? -EIO
                      : ext2_find_dirent(fs, parent_ino, name,
                                         &existing_ino, &existing_ft,
                                         &existing_blk, &existing_off);
    if (find_rc == 0) {
        ext2_unlock(fs);
        return -EEXIST;
    }
    if (find_rc != -ENOENT) {
        ext2_unlock(fs);
        return find_rc;  // -EIO / -ENOTDIR / -ENOMEM etc.
    }

    // 2) Allocate a new inode (mode = symlink | 0777). alloc_inode writes
    //    the on-disk inode to zero-init + mode + links_count=1.
    uint32_t ino = alloc_inode(fs, EXT2_S_IFLNK | 0777);
    if (ino == 0) {
        ext2_unlock(fs);
        return -ENOSPC;
    }

    // Track which long-symlink resources have been acquired so far, so each
    // rollback path can free exactly what was allocated up to that point.
    uint32_t target_blk = 0;   // 0 means "not allocated"
    uint8_t *block_buf = NULL; // non-NULL only while we own target_blk

    // 3) Initialize the inode: fast (inline in i_block) or long (data block).
    ext2_inode_t inode;
    int rc = ext2_symlink_fault_hit(EXT2_SYMLINK_TEST_READ_INODE)
                 ? -EIO
                 : ext2_read_inode(fs, ino, &inode);
    if (rc != 0) {
        free_inode(fs, ino);
        ext2_unlock(fs);
        return -EIO;
    }

    inode.i_size = (uint32_t)tlen;
    if (tlen <= 60) {
        // ── Fast symlink ──
        inode.i_blocks = 0;
        memset(inode.i_block, 0, sizeof(inode.i_block));
        memcpy(inode.i_block, target, tlen);
    } else {
        // ── Long symlink ──
        target_blk = alloc_block(fs);
        if (target_blk == 0) {
            free_inode(fs, ino);
            ext2_unlock(fs);
            return -ENOSPC;
        }
        inode.i_blocks = fs->block_size / 512;
        inode.i_block[0] = target_blk;

        block_buf = kmalloc(fs->block_size);
        if (!block_buf) {
            free_block(fs, target_blk);
            free_inode(fs, ino);
            ext2_unlock(fs);
            return -ENOMEM;
        }
        memcpy(block_buf, target, tlen);
        memset(block_buf + tlen, 0, fs->block_size - tlen);

        rc = ext2_symlink_fault_hit(EXT2_SYMLINK_TEST_WRITE_BLOCK)
                 ? -EIO
                 : ext2_write_block(fs, target_blk, block_buf);
        if (rc != 0) {
            kfree(block_buf);
            free_block(fs, target_blk);
            free_inode(fs, ino);
            ext2_unlock(fs);
            return -EIO;
        }
        kfree(block_buf);
        block_buf = NULL;
    }

    rc = ext2_symlink_fault_hit(EXT2_SYMLINK_TEST_WRITE_INODE)
             ? -EIO
             : ext2_write_inode(fs, ino, &inode);
    if (rc != 0) {
        if (inode.i_blocks > 0) free_block(fs, target_blk);
        free_inode(fs, ino);
        ext2_unlock(fs);
        return -EIO;
    }

    // 4) Persist inode + long target block before publishing dirent.
    if (ext2_write_barrier(fs) != 0) {
        if (inode.i_blocks > 0) free_block(fs, target_blk);
        free_inode(fs, ino);
        ext2_unlock(fs);
        return -EIO;
    }

    rc = ext2_symlink_fault_hit(EXT2_SYMLINK_TEST_DIRENT_ADD)
             ? -EIO
             : dirent_add(fs, parent_ino, name, ino, EXT2_FT_SYMLINK);
    if (rc != 0) {
        if (inode.i_blocks > 0) free_block(fs, target_blk);
        free_inode(fs, ino);
        ext2_unlock(fs);
        return rc;
    }

    ext2_unlock(fs);
    return 0;
}

// ── VFS unlink (delete file) ────────────────────────────
static __attribute__((noinline)) int ext2_vfs_unlink(struct vfs_node *dir, const char *name)
{
    if (!dir || !dir->mount || !name) return -EINVAL;
    ext2_fs_t *fs = (ext2_fs_t *)dir->mount->fs_data;

    ext2_lock(fs);

    uint32_t dir_ino = ext2_node_ino(dir);
    uint32_t target_ino, block, off;
    uint8_t file_type;

    int ret = ext2_find_dirent(fs, dir_ino, name,
                               &target_ino, &file_type, &block, &off);
    if (ret != 0) { ext2_unlock(fs); return ret; }

    // Remove dirent first + barrier before decrementing nlink / reclaiming
    if (dirent_del(fs, dir_ino, name) != 0 || ext2_write_barrier(fs) != 0) {
        ext2_unlock(fs);
        return -EIO;
    }

    ext2_inode_t inode;
    if (ext2_read_inode(fs, target_ino, &inode) != 0) {
        ext2_unlock(fs); return -EIO;
    }

    inode.i_links_count--;
    if (inode.i_links_count == 0) {
        ext2_write_inode(fs, target_ino, &inode);
        bool has_active = false;
        if (dir->mount) {
            spin_lock(&dir->mount->active_lock);
            vfs_active_nodes_mark_orphaned_locked(dir->mount, target_ino);
            has_active = vfs_active_nodes_has_ino_locked(dir->mount, target_ino, NULL);
            if (has_active) {
                ext2_mark_orphan_locked(fs, target_ino);
            }
            spin_unlock(&dir->mount->active_lock);
        }

        if (!has_active) {
            ext2_reclaim_orphan_inode_locked(fs, target_ino);
        }
    } else {
        ext2_write_inode(fs, target_ino, &inode);
    }

    ext2_unlock(fs);
    return 0;
}

// ── VFS mkdir ──────────────────────────────────────────
static __attribute__((noinline)) int ext2_vfs_mkdir(struct vfs_node *dir,
                                                    const char *name,
                                                    struct vfs_node **out)
{
    if (out) *out = NULL;
    if (!out || !dir || !dir->mount || !name) return -EINVAL;
    if (dir->node_flags & VFS_NODE_ORPHANED) return -ENOENT;
    ext2_fs_t *fs = (ext2_fs_t *)dir->mount->fs_data;

    // Pre-allocate vfs_node_t and name outside fs->lock
    vfs_node_t *node = calloc(1, sizeof(vfs_node_t));
    if (!node) return -ENOMEM;

    size_t nlen = strlen(name);
    if (nlen >= VFS_NAME_MAX) nlen = VFS_NAME_MAX - 1;
    node->name = strndup(name, nlen);
    if (!node->name) {
        kfree(node);
        return -ENOMEM;
    }

    ext2_lock(fs);

    uint32_t dir_ino = ext2_node_ino(dir);

    uint32_t dummy_ino, dummy_block, dummy_off;
    uint8_t dummy_type;
    if (ext2_find_dirent(fs, dir_ino, name, &dummy_ino, &dummy_type,
                         &dummy_block, &dummy_off) == 0) {
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EEXIST;
    }

    uint32_t new_ino = alloc_inode(fs, EXT2_S_IFDIR | 0755);
    if (new_ino == 0) {
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -ENOSPC;
    }

    // Allocate data block for "." and ".."
    uint32_t dir_blk = alloc_block(fs);
    if (dir_blk == 0) {
        free_inode(fs, new_ino);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -ENOSPC;
    }

    // Read inode to update i_block
    ext2_inode_t new_inode;
    if (ext2_read_inode(fs, new_ino, &new_inode) != 0) {
        free_block(fs, dir_blk);
        free_inode(fs, new_ino);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }
    // Initialize directory block with "." and ".." before persisting inode
    uint8_t *block_data = kmalloc(4096);
    if (!block_data) {
        free_block(fs, dir_blk);
        free_inode(fs, new_ino);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -ENOMEM;
    }
    memset(block_data, 0, fs->block_size);

    ext2_dirent_t *dot = (ext2_dirent_t *)block_data;
    dot->inode    = new_ino;
    dot->rec_len  = 12;
    dot->name_len = 1;
    dot->file_type = EXT2_FT_DIR;
    memcpy(dot->name, ".", 1);

    ext2_dirent_t *dotdot = (ext2_dirent_t *)(block_data + 12);
    dotdot->inode    = dir_ino;
    dotdot->rec_len  = fs->block_size - 12;
    dotdot->name_len = 2;
    dotdot->file_type = EXT2_FT_DIR;
    memcpy(dotdot->name, "..", 2);

    int blk_rc = ext2_write_block(fs, dir_blk, block_data);
    kfree(block_data);
    if (blk_rc != 0) {
        free_block(fs, dir_blk);
        free_inode(fs, new_ino);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    new_inode.i_block[0] = dir_blk;
    new_inode.i_blocks = fs->block_size / 512;
    new_inode.i_size = fs->block_size;
    new_inode.i_links_count = 2;
    if (ext2_write_inode(fs, new_ino, &new_inode) != 0) {
        free_block(fs, dir_blk);
        free_inode(fs, new_ino);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    // Update parent link count and new_ino's block group used_dirs_count
    uint32_t new_group = (new_ino - 1) / fs->inodes_per_group;
    ext2_inode_t dir_inode;
    if (ext2_read_inode(fs, dir_ino, &dir_inode) != 0) {
        free_block(fs, dir_blk);
        free_inode(fs, new_ino);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }
    dir_inode.i_links_count++;
    fs->bgdesc_table[new_group].bg_used_dirs_count++;

    if (ext2_write_inode(fs, dir_ino, &dir_inode) != 0 ||
        ext2_write_superblock(fs) != 0 ||
        ext2_write_barrier(fs) != 0 ||
        dirent_add(fs, dir_ino, name, new_ino, EXT2_FT_DIR) != 0) {
        // Rollback: free dir block, free inode, restore parent links & dir count
        free_block(fs, dir_blk);
        free_inode(fs, new_ino);
        dir_inode.i_links_count--;
        fs->bgdesc_table[new_group].bg_used_dirs_count--;
        (void)ext2_write_inode(fs, dir_ino, &dir_inode);
        (void)ext2_write_superblock(fs);
        ext2_unlock(fs);
        kfree(node->name);
        kfree(node);
        return -EIO;
    }

    node->type = VFS_DIR;
    node->mount = dir->mount;
    node->i_ops = dir->i_ops;
    node->f_ops = dir->f_ops;
    node->ino = new_ino;
    node->mode = EXT2_S_IFDIR | 0755;
    node->nlink = 2;
    node->parent = vfs_node_get(dir);
    node->fs_data = (void *)(uintptr_t)new_ino;
    node->size = fs->block_size;
    node->refcount = 1;

    vfs_active_node_register(node);

    ext2_unlock(fs);
    *out = node;
    return 0;
}

// ── VFS rmdir ──────────────────────────────────────────
static __attribute__((noinline)) int ext2_vfs_rmdir(struct vfs_node *dir, const char *name)
{
    if (!dir || !dir->mount || !name) return -EINVAL;
    ext2_fs_t *fs = (ext2_fs_t *)dir->mount->fs_data;

    ext2_lock(fs);

    uint32_t dir_ino = ext2_node_ino(dir);
    uint32_t target_ino, block, off;
    uint8_t file_type;

    int ret = ext2_find_dirent(fs, dir_ino, name,
                               &target_ino, &file_type, &block, &off);
    if (ret != 0) { ext2_unlock(fs); return ret; }

    file_type = ext2_resolve_file_type(fs, target_ino, file_type);
    if (file_type != EXT2_FT_DIR) {
        ext2_unlock(fs); return -ENOTDIR;
    }

    ext2_inode_t target_inode;
    if (ext2_read_inode(fs, target_ino, &target_inode) != 0) {
        ext2_unlock(fs); return -EIO;
    }

    // Check directory is empty (only "." and ".." entries with valid inode)
    uint8_t *bd = kmalloc(4096);
    if (!bd) { ext2_unlock(fs); return -ENOMEM; }
    for (uint32_t blk_idx = 0; ; blk_idx++) {
        uint32_t phys = ext2_bmap(fs, &target_inode, blk_idx);
        if (phys == 0) break;
        if (ext2_read_block(fs, phys, bd) != 0) break;

        uint32_t off2 = 0;
        while (off2 < fs->block_size) {
            ext2_dirent_t *de = (ext2_dirent_t *)(bd + off2);
            if (de->rec_len == 0) break;

            if (de->inode != 0 &&
                de->inode != target_ino &&
                de->inode != dir_ino) {
                kfree(bd);
                ext2_unlock(fs); return -ENOTEMPTY;
            }
            off2 += de->rec_len;
        }
    }

    kfree(bd);

    // Remove dirent from parent + barrier before decrementing links / reclaiming
    if (dirent_del(fs, dir_ino, name) != 0 || ext2_write_barrier(fs) != 0) {
        ext2_unlock(fs);
        return -EIO;
    }

    // Decrement parent links_count
    ext2_inode_t dir_inode;
    if (ext2_read_inode(fs, dir_ino, &dir_inode) == 0) {
        dir_inode.i_links_count--;
        (void)ext2_write_inode(fs, dir_ino, &dir_inode);
    }

    // Update target directory's block group used_dirs_count
    uint32_t target_group = (target_ino - 1) / fs->inodes_per_group;
    fs->bgdesc_table[target_group].bg_used_dirs_count--;
    (void)ext2_write_superblock(fs);

    target_inode.i_links_count = 0;
    ext2_write_inode(fs, target_ino, &target_inode);

    bool has_active = false;
    if (dir->mount) {
        spin_lock(&dir->mount->active_lock);
        vfs_active_nodes_mark_orphaned_locked(dir->mount, target_ino);
        has_active = vfs_active_nodes_has_ino_locked(dir->mount, target_ino, NULL);
        if (has_active) {
            ext2_mark_orphan_locked(fs, target_ino);
        }
        spin_unlock(&dir->mount->active_lock);
    }

    if (!has_active) {
        ext2_reclaim_orphan_inode_locked(fs, target_ino);
    }

    ext2_unlock(fs);
    return 0;
}

// ── VFS readdir implementation ──────────────────────────
static __attribute__((noinline)) int ext2_vfs_readdir(struct vfs_node *node, uint64_t index,
                             struct vfs_dirent *entry)
{
    if (!node || !entry) return -1;
    if (node->type != VFS_DIR) return -1;

    uint32_t ino = ext2_node_ino(node);
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;

    ext2_lock(fs);

    ext2_inode_t dir_inode;
    if (ext2_read_inode(fs, ino, &dir_inode) != 0) {
        ext2_unlock(fs); return -1;
    }
    if (!(dir_inode.i_mode & EXT2_S_IFDIR)) {
        ext2_unlock(fs); return -1;
    }

    uint8_t *block_data = kmalloc(4096);
    if (!block_data) { ext2_unlock(fs); return -ENOMEM; }
    uint64_t entry_idx = 0;

    for (uint32_t blk_idx = 0; ; blk_idx++) {
        uint32_t phys = ext2_bmap(fs, &dir_inode, blk_idx);
        if (phys == 0) break;

        if (ext2_read_block(fs, phys, block_data) != 0) break;

        uint32_t off = 0;
        while (off < fs->block_size) {
            ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
            if (de->rec_len == 0) break;

            if (de->inode != 0) {
                if (entry_idx == index) {
                    size_t nlen = de->name_len;
                    if (nlen >= VFS_NAME_MAX) nlen = VFS_NAME_MAX - 1;
                    memcpy(entry->name, de->name, nlen);
                    entry->name[nlen] = '\0';
                    entry->ino  = de->inode;
                    entry->size = 0;
                    // ext2 dirent file_type identifies the on-disk entry kind;
                    // fall back to inode i_mode when EXT2_FT_UNKNOWN.
                    uint8_t resolved_ft = ext2_resolve_file_type(fs, de->inode, de->file_type);
                    switch (resolved_ft) {
                        case EXT2_FT_DIR:     entry->type = VFS_DIR;     break;
                        case EXT2_FT_SYMLINK: entry->type = VFS_SYMLINK; break;
                        default:              entry->type = VFS_FILE;    break;
                    }

                    // ext2 dirent has no size field — read from inode.
                    // Populate for both FILE (rsize) and SYMLINK (target
                    // length) so lstat reports correct st_size.
                    if (entry->type == VFS_FILE || entry->type == VFS_SYMLINK) {
                        ext2_inode_t _inode;
                        if (ext2_read_inode(fs, de->inode, &_inode) == 0)
                            entry->size = _inode.i_size;
                    }
                    kfree(block_data);
                    ext2_unlock(fs);
                    return 0;
                }
                entry_idx++;
            }
            off += de->rec_len;
        }
    }

    kfree(block_data);
    entry->name[0] = '\0';
    ext2_unlock(fs);
    return 0;
}

// ── VFS readlink implementation ────────────────────────
// Reads the symlink target into `buf`. Two storage forms:
//   fast symlink (i_blocks == 0): target inline in i_block[0..59] (60 B max)
//   long symlink (i_blocks > 0):  target lives in i_block[0]'s data block
// Honors caller's bufsize — truncates silently (matches readlink(2)).
// Holds fs->lock for the duration; returns -EINVAL/-EIO on error or tlen.
static __attribute__((noinline)) int ext2_vfs_readlink(struct vfs_node *node, char *buf,
                             size_t size)
{
    if (!node || !buf || size == 0) return -EINVAL;
    if (!node->mount) return -EINVAL;
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;

    ext2_lock(fs);

    ext2_inode_t inode;
    if (ext2_read_inode(fs, ext2_node_ino(node), &inode) != 0) {
        ext2_unlock(fs); return -EIO;
    }

    int rc;
    if (inode.i_blocks == 0) {
        // Fast symlink: target inline in i_block[0..59]
        size_t tlen = inode.i_size;
        if (tlen > sizeof(inode.i_block)) tlen = sizeof(inode.i_block);
        if (tlen > size) tlen = size;
        memcpy(buf, inode.i_block, tlen);
        rc = (int)tlen;
    } else {
        // Long symlink: target in i_block[0]'s data block
        uint32_t phys = inode.i_block[0];
        if (phys == 0) { ext2_unlock(fs); return -EIO; }

        uint8_t *block_buf = kmalloc(fs->block_size);
        if (!block_buf) { ext2_unlock(fs); return -ENOMEM; }
        if (ext2_read_block(fs, phys, block_buf) != 0) {
            kfree(block_buf); ext2_unlock(fs); return -EIO;
        }
        size_t tlen = inode.i_size;
        if (tlen > fs->block_size) tlen = fs->block_size;
        if (tlen > size) tlen = size;
        memcpy(buf, block_buf, tlen);
        kfree(block_buf);
        rc = (int)tlen;
    }
    ext2_unlock(fs);
    return rc;
}

// ── VFS rename ──────────────────────────────────────────
static __attribute__((noinline)) int ext2_vfs_rename(struct vfs_node *olddir, const char *oldname,
                            struct vfs_node *newdir, const char *newname)
{
    if (!olddir || !olddir->mount || !oldname || !newdir || !newdir->mount || !newname)
        return -EINVAL;
    ext2_fs_t *fs = (ext2_fs_t *)olddir->mount->fs_data;

    ext2_lock(fs);

    uint32_t old_ino = ext2_node_ino(olddir);
    uint32_t new_ino_dir = ext2_node_ino(newdir);
    uint32_t target_ino, block, off;
    uint8_t file_type;

    int ret = ext2_find_dirent(fs, old_ino, oldname,
                               &target_ino, &file_type, &block, &off);
    if (ret != 0) { ext2_unlock(fs); return ret; }

    // Check if target exists in newdir
    uint32_t exist_ino, exist_block, exist_off;
    uint8_t exist_type;
    int exists = ext2_find_dirent(fs, new_ino_dir, newname,
                                  &exist_ino, &exist_type,
                                  &exist_block, &exist_off);
#ifdef OS01_HOST_TEST
    if (s_ext2_test_fail_rename_lookup) {
        s_ext2_test_fail_rename_lookup = false;
        exists = -EIO;
    }
#endif
    if (exists == 0 && exist_ino == target_ino) {
        // Same inode (e.g. oldpath == newpath or a hard-link alias):
        // no-op success before any deletion or orphan write.
        ext2_unlock(fs);
        return 0;
    }
    if (exists != 0 && exists != -ENOENT) {
        ext2_unlock(fs);
        return exists;
    }

    file_type = ext2_resolve_file_type(fs, target_ino, file_type);

    /*
     * Single-sector in-place rename commit: for same-directory, regular-file,
     * equal-length renames where target does not exist and the dirent header
     * + name lie wholly within one 512B sector, overwrite only that sector so
     * every power-loss cut sees strictly oldname or newname pointing to
     * target_ino without extra metadata flushes.
     */
    if (old_ino == new_ino_dir && exists == -ENOENT &&
        file_type == EXT2_FT_REG_FILE) {
        size_t old_len = strlen(oldname);
        size_t new_len = strlen(newname);
        bool special_name =
            old_len == 0 || new_len == 0 ||
            (old_len == 1 && oldname[0] == '.') ||
            (old_len == 2 && oldname[0] == '.' && oldname[1] == '.') ||
            (new_len == 1 && newname[0] == '.') ||
            (new_len == 2 && newname[0] == '.' && newname[1] == '.');
        if (!special_name && old_len == new_len &&
            off < fs->block_size &&
            sizeof(ext2_dirent_t) + old_len <= fs->block_size - off) {
            uint32_t sec_first = off / 512u;
            uint32_t sec_last = (off + (uint32_t)(sizeof(ext2_dirent_t) + old_len) - 1u) / 512u;
            if (sec_first == sec_last) {
                uint8_t *block_data = kmalloc(4096);
                if (!block_data) {
                    ext2_unlock(fs);
                    return -ENOMEM;
                }
                if (ext2_read_block(fs, block, block_data) != 0) {
                    kfree(block_data);
                    ext2_unlock(fs);
                    return -EIO;
                }
                ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
                uint32_t min_rec = ALIGN4(sizeof(ext2_dirent_t) + old_len);
                if (de->inode != target_ino ||
                    de->name_len != old_len ||
                    de->rec_len < min_rec ||
                    de->rec_len > fs->block_size - off ||
                    memcmp(de->name, oldname, old_len) != 0) {
                    kfree(block_data);
                    ext2_unlock(fs);
                    return -EIO;
                }
                memcpy(de->name, newname, new_len);
                int wrc = ext2_write_block_sectors(fs, block, block_data, sec_first, 1u);
                kfree(block_data);
                ext2_unlock(fs);
                return wrc == 0 ? 0 : -EIO;
            }
        }
    }

    ext2_inode_t *inobuf = kmalloc(2 * sizeof(ext2_inode_t));
    if (!inobuf) { ext2_unlock(fs); return -ENOMEM; }
    ext2_inode_t *ino_a = &inobuf[0];
    ext2_inode_t *ino_b = &inobuf[1];

    if (exists == 0) {
        exist_type = ext2_resolve_file_type(fs, exist_ino, exist_type);
        // POSIX type compatibility checks
        if (file_type != EXT2_FT_DIR && exist_type == EXT2_FT_DIR) {
            kfree(inobuf);
            ext2_unlock(fs);
            return -EISDIR;
        }
        if (file_type == EXT2_FT_DIR && exist_type != EXT2_FT_DIR) {
            kfree(inobuf);
            ext2_unlock(fs);
            return -ENOTDIR;
        }
        if (exist_type == EXT2_FT_DIR) {
            if (ext2_read_inode(fs, exist_ino, ino_a) != 0) {
                kfree(inobuf);
                ext2_unlock(fs);
                return -EIO;
            }
            uint8_t *bd = kmalloc(4096);
            if (!bd) { kfree(inobuf); ext2_unlock(fs); return -ENOMEM; }
            for (uint32_t bi = 0; ; bi++) {
                uint32_t p = ext2_bmap(fs, ino_a, bi);
                if (p == 0) break;
                if (ext2_read_block(fs, p, bd) != 0) {
                    kfree(bd); kfree(inobuf); ext2_unlock(fs); return -EIO;
                }
                uint32_t o2 = 0;
                while (o2 < fs->block_size) {
                    ext2_dirent_t *de = (ext2_dirent_t *)(bd + o2);
                    if (de->rec_len == 0) break;
                    if (de->inode != 0 && de->inode != exist_ino && de->inode != new_ino_dir) {
                        kfree(bd); kfree(inobuf); ext2_unlock(fs); return -ENOTEMPTY;
                    }
                    o2 += de->rec_len;
                }
            }
            kfree(bd);
        }
    }

    // Step 1: Bump link counts before publishing new directory reference
    if (ext2_read_inode(fs, target_ino, ino_a) != 0) {
        kfree(inobuf); ext2_unlock(fs); return -EIO;
    }
    ino_a->i_links_count++;
    if (ext2_write_inode(fs, target_ino, ino_a) != 0) {
        kfree(inobuf); ext2_unlock(fs); return -EIO;
    }

    bool bumped_newdir = false;
    if (exists != 0 && file_type == EXT2_FT_DIR && old_ino != new_ino_dir) {
        if (ext2_read_inode(fs, new_ino_dir, ino_b) != 0) {
            ino_a->i_links_count--;
            (void)ext2_write_inode(fs, target_ino, ino_a);
            kfree(inobuf); ext2_unlock(fs); return -EIO;
        }
        ino_b->i_links_count++;
        if (ext2_write_inode(fs, new_ino_dir, ino_b) != 0) {
            ino_a->i_links_count--;
            (void)ext2_write_inode(fs, target_ino, ino_a);
            kfree(inobuf); ext2_unlock(fs); return -EIO;
        }
        bumped_newdir = true;
    }

    if (ext2_write_barrier(fs) != 0) {
        ino_a->i_links_count--;
        (void)ext2_write_inode(fs, target_ino, ino_a);
        if (bumped_newdir) {
            ino_b->i_links_count--;
            (void)ext2_write_inode(fs, new_ino_dir, ino_b);
        }
        kfree(inobuf); ext2_unlock(fs); return -EIO;
    }

    // Step 2: Publish newname (atomic replace if exists, otherwise add)
    int pub_ret;
    if (exists == 0) {
        pub_ret = dirent_replace_inode(fs, new_ino_dir, exist_block, exist_off,
                                       target_ino, file_type, exist_type);
    } else {
        pub_ret = dirent_add(fs, new_ino_dir, newname, target_ino, file_type);
    }
    if (pub_ret != 0) {
        ino_a->i_links_count--;
        (void)ext2_write_inode(fs, target_ino, ino_a);
        if (bumped_newdir) {
            ino_b->i_links_count--;
            (void)ext2_write_inode(fs, new_ino_dir, ino_b);
        }
        kfree(inobuf); ext2_unlock(fs); return pub_ret;
    }

    if (ext2_write_barrier(fs) != 0) {
        kfree(inobuf); ext2_unlock(fs); return -EIO;
    }

    // Step 3: Cross-directory directory move — update ".." before removing oldname
    if (file_type == EXT2_FT_DIR && old_ino != new_ino_dir) {
        if (ext2_read_inode(fs, target_ino, ino_a) != 0) {
            kfree(inobuf); ext2_unlock(fs); return -EIO;
        }
        uint32_t first_block = ino_a->i_block[0];
        uint8_t *dir_data = kmalloc(4096);
        if (!dir_data) { kfree(inobuf); ext2_unlock(fs); return -ENOMEM; }
        if (ext2_read_block(fs, first_block, dir_data) != 0) {
            kfree(dir_data); kfree(inobuf); ext2_unlock(fs); return -EIO;
        }
        ext2_dirent_t *dotdot = (ext2_dirent_t *)(dir_data + 12);
        dotdot->inode = new_ino_dir;
        int drc = ext2_write_block(fs, first_block, dir_data);
        kfree(dir_data);
        if (drc != 0 || ext2_write_barrier(fs) != 0) {
            kfree(inobuf); ext2_unlock(fs); return -EIO;
        }
    }

    // Step 4: Remove oldname + barrier before decrementing links / reclaiming exist_ino
    int del_ret = dirent_del(fs, old_ino, oldname);
    if (del_ret != 0) {
        log_err("ext2_rename: dirent_del(%s) failed ret=%d\n", oldname, del_ret);
        kfree(inobuf); ext2_unlock(fs); return del_ret;
    }
    if (ext2_write_barrier(fs) != 0) {
        kfree(inobuf); ext2_unlock(fs); return -EIO;
    }

    // Step 5: Decrement temporary target link bump & update ctime
    if (ext2_read_inode(fs, target_ino, ino_a) == 0) {
        if (ino_a->i_links_count > 0)
            ino_a->i_links_count--;
        ino_a->i_ctime = 0;
        (void)ext2_write_inode(fs, target_ino, ino_a);
    }

    // Step 6: Adjust parent link counts & reclaim overwritten target if any
    if (exists == 0) {
        if (exist_type == EXT2_FT_DIR) {
            // Same-dir overwrite: new_ino_dir loses one child dir.
            // Cross-dir overwrite: new_ino_dir net change is 0; old_ino loses target_ino.
            uint32_t dec_parent = (old_ino == new_ino_dir) ? new_ino_dir : old_ino;
            if (ext2_read_inode(fs, dec_parent, ino_b) == 0) {
                ino_b->i_links_count--;
                (void)ext2_write_inode(fs, dec_parent, ino_b);
            }
            uint32_t exist_group = (exist_ino - 1) / fs->inodes_per_group;
            fs->bgdesc_table[exist_group].bg_used_dirs_count--;
            (void)ext2_write_superblock(fs);

            if (ext2_read_inode(fs, exist_ino, ino_a) == 0) {
                ino_a->i_links_count = 0;
                (void)ext2_write_inode(fs, exist_ino, ino_a);
            }
            bool has_active = false;
            if (olddir->mount) {
                spin_lock(&olddir->mount->active_lock);
                vfs_active_nodes_mark_orphaned_locked(olddir->mount, exist_ino);
                has_active = vfs_active_nodes_has_ino_locked(olddir->mount, exist_ino, NULL);
                if (has_active)
                    ext2_mark_orphan_locked(fs, exist_ino);
                spin_unlock(&olddir->mount->active_lock);
            }
            if (!has_active)
                ext2_reclaim_orphan_inode_locked(fs, exist_ino);
        } else {
            if (ext2_read_inode(fs, exist_ino, ino_a) == 0) {
                if (ino_a->i_links_count > 0)
                    ino_a->i_links_count--;
                if (ino_a->i_links_count == 0) {
                    (void)ext2_write_inode(fs, exist_ino, ino_a);
                    bool has_active = false;
                    if (olddir->mount) {
                        spin_lock(&olddir->mount->active_lock);
                        vfs_active_nodes_mark_orphaned_locked(olddir->mount, exist_ino);
                        has_active = vfs_active_nodes_has_ino_locked(olddir->mount, exist_ino, NULL);
                        if (has_active)
                            ext2_mark_orphan_locked(fs, exist_ino);
                        spin_unlock(&olddir->mount->active_lock);
                    }
                    if (!has_active)
                        ext2_reclaim_orphan_inode_locked(fs, exist_ino);
                } else {
                    (void)ext2_write_inode(fs, exist_ino, ino_a);
                }
            }
        }
    } else if (file_type == EXT2_FT_DIR && old_ino != new_ino_dir) {
        if (ext2_read_inode(fs, old_ino, ino_b) == 0) {
            ino_b->i_links_count--;
            (void)ext2_write_inode(fs, old_ino, ino_b);
        }
    }

    kfree(inobuf);
    ext2_unlock(fs);
    return 0;
}

static void ext2_fill_vfs_node(vfs_node_t *node, uint32_t ino,
                               const ext2_inode_t *disk_ino)
{
    node->ino   = ino;
    node->size  = disk_ino->i_size;
    node->mode  = disk_ino->i_mode;
    node->uid   = disk_ino->i_uid;
    node->gid   = disk_ino->i_gid;
    node->nlink = disk_ino->i_links_count;
    node->atime = disk_ino->i_atime;
    node->mtime = disk_ino->i_mtime;
    node->ctime = disk_ino->i_ctime;
}

static int ext2_iop_lookup(struct vfs_node *dir, const char *name,
                           struct vfs_node **out)
{
    if (!out) return -EINVAL;
    *out = NULL;
    if (!dir || !dir->mount || !name) return -EINVAL;
    if (dir->type != VFS_DIR) return -ENOTDIR;

    ext2_fs_t *fs = (ext2_fs_t *)dir->mount->fs_data;
    uint32_t dir_ino = ext2_node_ino(dir);

    // Pre-allocate vfs_node_t and name outside fs->lock
    vfs_node_t *child = (vfs_node_t *)calloc(1, sizeof(vfs_node_t));
    if (!child) return -ENOMEM;

    child->name = strndup(name, VFS_NAME_MAX - 1);
    if (!child->name) {
        kfree(child);
        return -ENOMEM;
    }

    ext2_lock(fs);

    uint32_t child_ino = 0, blk = 0, off = 0;
    uint8_t ft = 0;
    int rc = ext2_find_dirent(fs, dir_ino, name, &child_ino, &ft, &blk, &off);
    if (rc != 0) {
        ext2_unlock(fs);
        kfree(child->name);
        kfree(child);
        return rc;
    }

    ext2_inode_t disk_ino;
    if (ext2_read_inode(fs, child_ino, &disk_ino) != 0) {
        ext2_unlock(fs);
        kfree(child->name);
        kfree(child);
        return -EIO;
    }

    switch (ft) {
    case EXT2_FT_DIR:     child->type = VFS_DIR;     break;
    case EXT2_FT_SYMLINK: child->type = VFS_SYMLINK; break;
    case EXT2_FT_CHRDEV:  child->type = VFS_CHRDEV;  break;
    case EXT2_FT_BLKDEV:  child->type = VFS_BLKDEV;  break;
    default:
        if ((disk_ino.i_mode & 0xF000) == EXT2_S_IFDIR)
            child->type = VFS_DIR;
        else if ((disk_ino.i_mode & 0xF000) == EXT2_S_IFLNK)
            child->type = VFS_SYMLINK;
        else
            child->type = VFS_FILE;
        break;
    }

    ext2_fill_vfs_node(child, child_ino, &disk_ino);
    child->mount    = dir->mount;
    child->parent   = vfs_node_get(dir);
    child->fs_data  = (void *)(uintptr_t)child_ino;
    child->i_ops    = &ext2_iops;
    child->f_ops    = &ext2_fops;
    child->refcount = 1;

    vfs_active_node_register(child);

    ext2_unlock(fs);

    *out = child;
    return 0;
}

static int ext2_iop_getattr(struct vfs_node *node, struct stat *buf)
{
    if (!node || !node->mount || !buf) return -1;
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;
    uint32_t ino = ext2_node_ino(node);

    ext2_lock(fs);
    ext2_inode_t disk_ino;
    int rc = ext2_read_inode(fs, ino, &disk_ino);
    if (rc == 0) {
        ext2_fill_vfs_node(node, ino, &disk_ino);
    }
    ext2_unlock(fs);

    if (rc != 0) return -EIO;
    int grc = vfs_generic_getattr(node, buf);
    if (grc != 0) return grc;
    buf->st_blksize = fs->block_size;
    buf->st_blocks  = disk_ino.i_blocks;
    return 0;
}

static void ext2_iop_evict_node(struct vfs_node *node)
{
    if (!node || !node->mount) return;
    if (node == node->mount->root || (node->node_flags & VFS_NODE_MOUNT_STUB)) {
        vfs_active_node_unregister(node);
        return;
    }
    ext2_fs_t *fs = (ext2_fs_t *)node->mount->fs_data;
    if (!fs) return;

    uint32_t ino = (uint32_t)node->ino;
    bool should_reclaim = false;

    ext2_lock(fs);
    spin_lock(&node->mount->active_lock);

    vfs_active_node_unregister_locked(node->mount, node);

    bool other_active = vfs_active_nodes_has_ino_locked(node->mount, ino, NULL);
    if (!other_active &&
        ((node->node_flags & VFS_NODE_ORPHANED) || ext2_is_orphan_locked(fs, ino))) {
        if (!ext2_is_orphan_locked(fs, ino)) {
            ext2_mark_orphan_locked(fs, ino);
        }
        if (ext2_claim_orphan_reclaim_locked(fs, ino)) {
            should_reclaim = true;
        } else if (!ext2_is_orphan_locked(fs, ino)) {
            // If orphans table was full and mark failed, reclaim directly as sole reclaimer
            should_reclaim = true;
        }
    }
    spin_unlock(&node->mount->active_lock);

    if (should_reclaim) {
        ext2_reclaim_orphan_inode_locked(fs, ino);
    }
    ext2_unlock(fs);
}

// ── VFS operations table ────────────────────────────────
const vfs_inode_ops_t ext2_iops = {
    .lookup     = ext2_iop_lookup,
    .getattr    = ext2_iop_getattr,
    .readlink   = ext2_vfs_readlink,
    .symlink    = ext2_vfs_symlink,
    .create     = ext2_vfs_create,
    .unlink     = ext2_vfs_unlink,
    .mkdir      = ext2_vfs_mkdir,
    .rmdir      = ext2_vfs_rmdir,
    .rename     = ext2_vfs_rename,
    .truncate   = ext2_vfs_truncate,
    .evict_node = ext2_iop_evict_node,
};

const vfs_file_ops_t ext2_fops = {
    .read     = ext2_vfs_read,
    .write    = ext2_vfs_write,
    .append   = ext2_vfs_append,
    .readdir  = ext2_vfs_readdir,
};

// ── ext2_init (mount) ───────────────────────────────────
int ext2_init(block_device_t *dev, ext2_fs_t **out_fs)
{
    *out_fs = NULL;
    if (!dev || !dev->present) return -1;

    ext2_fs_t *fs = calloc(1, sizeof(ext2_fs_t));
    if (!fs) return -1;
    fs->dev = dev;
    mutex_init(&fs->lock);

    // Read superblock (byte 1024 = sector 2)
    uint8_t *sb_buf = kmalloc(1024);
    if (!sb_buf) { kfree(fs); return -ENOMEM; }
    if (block_device_read(dev, 2, 2, sb_buf) != 0) {
        kfree(sb_buf); kfree(fs); return -1;
    }

    ext2_superblock_t *sb = (ext2_superblock_t *)sb_buf;
    if (sb->s_magic != EXT2_MAGIC) {
        debug_fs("ext2: bad magic %#x\n", sb->s_magic);
        kfree(sb_buf); kfree(fs); return -1;
    }

    // Reject incompatible features we can't handle
    // EXT2_FEATURE_INCOMPAT_EXTENTS (0x0040) would cause bmap errors
    if (sb->s_feature_incompat & 0x0040) {
        debug_fs("ext2: unsupported feature (extents)\n");
        kfree(sb_buf); kfree(fs); return -1;
    }

    // Cache superblock for writeback without dropping fields beyond the
    // prefix we actively maintain (s_reserved_gdt_blocks, hash seed, ...).
    memcpy(&fs->sb_raw, sb_buf, sizeof(ext2_superblock_t));
    memcpy(fs->sb_tail, sb_buf + sizeof(ext2_superblock_t), sizeof(fs->sb_tail));
    kfree(sb_buf);  // sb_buf no longer needed — data cached in fs->sb_raw/sb_tail

    fs->block_size   = 1024u << fs->sb_raw.s_log_block_size;
    if (fs->block_size > 4096) { kfree(fs); return -1; }
    fs->sectors_per_block = fs->block_size / 512;
    fs->blocks_per_group  = fs->sb_raw.s_blocks_per_group;
    fs->inodes_per_group  = fs->sb_raw.s_inodes_per_group;
    fs->num_block_groups  = (fs->sb_raw.s_blocks_count + fs->blocks_per_group - 1)
                            / fs->blocks_per_group;
    fs->inode_size = (fs->sb_raw.s_inode_size != 0) ? fs->sb_raw.s_inode_size : 128;

    // bgdesc table starts at block after superblock
    uint32_t sb_block     = (fs->block_size == 1024) ? 1u : 0u;
    uint32_t bgdesc_block = sb_block + 1;

    uint32_t table_size   = fs->num_block_groups * sizeof(ext2_bgdesc_t);
    uint32_t table_blocks = (table_size + fs->block_size - 1) / fs->block_size;
    fs->bgdesc_block = bgdesc_block;
    fs->bgdesc_table_blocks = table_blocks;
    fs->bgdesc_table = kmalloc(table_blocks * fs->block_size);
    if (!fs->bgdesc_table) { kfree(fs); return -1; }

    for (uint32_t i = 0; i < table_blocks; i++) {
        if (ext2_read_block(fs, bgdesc_block + i,
            (uint8_t *)fs->bgdesc_table + i * fs->block_size) != 0)
        {
            kfree(fs->bgdesc_table); kfree(fs); return -1;
        }
    }

    debug_fs("ext2: mounted — ino_size=%u blk_size=%u groups=%u\n",
             fs->inode_size, fs->block_size, fs->num_block_groups);
    *out_fs = fs;
#ifdef OS01_SELFTEST
    ext2_selftest_fs = fs;
#endif
    return 0;
}

static int ext2_fs_mount(struct vfs_mount *mp, block_device_t *dev, void *data)
{
    (void)data;
    ext2_fs_t *fs = NULL;
    int rc = ext2_init(dev, &fs);
    if (rc != 0) {
        return rc < 0 ? rc : -EIO;
    }
    mp->i_ops = &ext2_iops;
    mp->f_ops = &ext2_fops;
    mp->fs_data = fs;
    mp->root->i_ops = &ext2_iops;
    mp->root->f_ops = &ext2_fops;
    mp->root->ino = EXT2_ROOT_INO;
    mp->root->nlink = 2;

    ext2_inode_t root_ino;
    if (ext2_read_inode(fs, EXT2_ROOT_INO, &root_ino) == 0) {
        ext2_fill_vfs_node(mp->root, EXT2_ROOT_INO, &root_ino);
    }
    return 0;
}

static void ext2_fs_unmount(struct vfs_mount *mp)
{
    if (!mp || !mp->fs_data) return;
    ext2_fs_t *fs = (ext2_fs_t *)mp->fs_data;
    if (fs->bgdesc_table) {
        kfree(fs->bgdesc_table);
        fs->bgdesc_table = NULL;
    }
    kfree(fs);
    mp->fs_data = NULL;
}

static vfs_fs_type_t ext2_fs_type = {
    .name     = "ext2",
    .fs_flags = VFS_FS_REQUIRES_DEV,
    .mount    = ext2_fs_mount,
    .unmount  = ext2_fs_unmount,
};

int ext2_register_fs(void)
{
    return vfs_register_filesystem(&ext2_fs_type);
}

#ifdef OS01_SELFTEST
// Tests registered by selftest_run_all() via forward declarations in selftest.c

// Get the ext2_fs_t set by ext2_init. Returns NULL if FS not mounted yet.
static ext2_fs_t *ext2_selftest_get_fs(void)
{
    return ext2_selftest_fs;
}

int ext2_selftest_magic(void)
{
    if (EXT2_MAGIC != 0xEF53) return -1;
    return 0;
}

int ext2_selftest_struct_sizes(void)
{
    if (sizeof(ext2_inode_t) != 116) return -1;
    if (sizeof(ext2_bgdesc_t) != 32) return -1;
    if (sizeof(ext2_dirent_t) != 8) return -1;
    return 0;
}

// Save/restore: bitmap block + bgdesc block + superblock
int ext2_selftest_block_alloc(void)
{
    ext2_fs_t *fs = ext2_selftest_get_fs();
    if (!fs) return 0;  // SKIP -- AHCI not ready

    uint8_t *save_bitmap = NULL, *save_bgdesc = NULL, *save_sb = NULL, *save_blk = NULL;

    ext2_lock(fs);

    // Choose first group that has free blocks
    uint32_t g = 0;
    while (g < fs->num_block_groups && fs->bgdesc_table[g].bg_free_blocks_count == 0)
        g++;
    if (g >= fs->num_block_groups) { ext2_unlock(fs); return 0; }

    uint32_t bitmap_block = fs->bgdesc_table[g].bg_block_bitmap;
    // g * sizeof(ext2_bgdesc_t) / fs->block_size: index into the bgdesc
    // table blocks (not absolute block number -- may be 0 when block_size is
    // larger than a single descriptor).  We add it to fs->bgdesc_block to
    // get the physical block on disk.
    uint32_t bgdesc_blk_off = g * sizeof(ext2_bgdesc_t) / fs->block_size;
    uint32_t bgdesc_phys_blk = fs->bgdesc_block + bgdesc_blk_off;

    // Save
    save_bitmap = kmalloc(4096);
    save_bgdesc = kmalloc(4096);
    save_sb = kmalloc(1024);
    if (!save_bitmap || !save_bgdesc || !save_sb) goto cleanup;
    ext2_read_block(fs, bitmap_block, save_bitmap);
    ext2_read_block(fs, bgdesc_phys_blk, save_bgdesc);
    block_device_read(fs->dev, 2, 2, save_sb);

    // Test: allocate a block
    uint32_t blk = alloc_block(fs);
    if (blk == 0) {
        // Restore and skip
        ext2_write_block(fs, bitmap_block, save_bitmap);
        ext2_write_block(fs, bgdesc_phys_blk, save_bgdesc);
        block_device_write(fs->dev, 2, 2, save_sb);
        goto cleanup;
    }

    // Save the block content BEFORE free_block (alloc_block zeroes it)
    save_blk = kmalloc(4096);
    if (!save_blk) { free_block(fs, blk); goto cleanup; }
    ext2_read_block(fs, blk, save_blk);

    // Free it
    free_block(fs, blk);

    // Restore bitmap + bgdesc + superblock + block content
    ext2_write_block(fs, blk, save_blk);
    ext2_write_block(fs, bitmap_block, save_bitmap);
    ext2_write_block(fs, bgdesc_phys_blk, save_bgdesc);
    block_device_write(fs->dev, 2, 2, save_sb);

cleanup:
    if (save_blk) kfree(save_blk);
    if (save_sb) kfree(save_sb);
    if (save_bgdesc) kfree(save_bgdesc);
    if (save_bitmap) kfree(save_bitmap);
    ext2_unlock(fs);
    return 0;
}

int ext2_selftest_inode_alloc(void)
{
    ext2_fs_t *fs = ext2_selftest_get_fs();
    if (!fs) return 0;

    uint8_t *save_ibitmap = NULL, *save_sb = NULL, *save_itable = NULL;
    int ret = 0;

    ext2_lock(fs);

    uint32_t g = 0;
    while (g < fs->num_block_groups && fs->bgdesc_table[g].bg_free_inodes_count == 0)
        g++;
    if (g >= fs->num_block_groups) { ext2_unlock(fs); return 0; }

    uint32_t inode_bitmap_block = fs->bgdesc_table[g].bg_inode_bitmap;
    uint32_t inode_table_start  = fs->bgdesc_table[g].bg_inode_table;

    // Save bitmap and superblock (alloc_inode/free_inode touch these)
    save_ibitmap = kmalloc(4096);
    save_sb = kmalloc(1024);
    if (!save_ibitmap || !save_sb) { ret = -1; goto cleanup; }
    ext2_read_block(fs, inode_bitmap_block, save_ibitmap);
    block_device_read(fs->dev, 2, 2, save_sb);

    // Test: allocate, then figure out which inode table block was written
    uint32_t ino = alloc_inode(fs, EXT2_S_IFREG | 0644);
    if (ino == 0) {
        ext2_write_block(fs, inode_bitmap_block, save_ibitmap);
        block_device_write(fs->dev, 2, 2, save_sb);
        ret = -1;
        goto cleanup;
    }

    // Compute the inode table block that was modified, save it for restore
    uint32_t ag = (ino - 1) / fs->inodes_per_group;
    uint32_t aidx = (ino - 1) % fs->inodes_per_group;
    uint32_t inodes_per_blk = fs->block_size / fs->inode_size;
    uint32_t itable_blk = fs->bgdesc_table[ag].bg_inode_table + aidx / inodes_per_blk;
    save_itable = kmalloc(4096);
    if (!save_itable) { free_inode(fs, ino); ret = -1; goto cleanup; }
    ext2_read_block(fs, itable_blk, save_itable);

    free_inode(fs, ino);

    // Restore
    ext2_write_block(fs, inode_bitmap_block, save_ibitmap);
    block_device_write(fs->dev, 2, 2, save_sb);
    ext2_write_block(fs, itable_blk, save_itable);

cleanup:
    if (save_itable) kfree(save_itable);
    if (save_sb) kfree(save_sb);
    if (save_ibitmap) kfree(save_ibitmap);
    ext2_unlock(fs);
    return ret;
}

int ext2_selftest_dirent_roundtrip(void)
{
    ext2_fs_t *fs = ext2_selftest_get_fs();
    if (!fs) return 0;

    uint8_t *save_dir_blk = NULL, *save_itable_blk = NULL, *save_sb = NULL;
    int ret = 0;

    ext2_lock(fs);

    // Use root inode (2) as the test directory
    uint32_t dir_ino = EXT2_ROOT_INO;

    // Save: root directory data blocks + root inode table block
    ext2_inode_t root_inode;
    ext2_read_inode(fs, dir_ino, &root_inode);

    // Save first dir block
    uint32_t first_phys = ext2_bmap(fs, &root_inode, 0);
    if (first_phys == 0) { ext2_unlock(fs); return 0; }
    save_dir_blk = kmalloc(4096);
    if (!save_dir_blk) goto cleanup;
    ext2_read_block(fs, first_phys, save_dir_blk);

    // Save root inode table entry (root is always ino 2, group 0)
    uint32_t inodes_per_blk = fs->block_size / fs->inode_size;
    uint32_t root_idx = (dir_ino - 1) % inodes_per_blk;
    uint32_t root_group = (dir_ino - 1) / fs->inodes_per_group;
    uint32_t root_itable_blk = fs->bgdesc_table[root_group].bg_inode_table
                               + ((dir_ino - 1) / inodes_per_blk);

    save_itable_blk = kmalloc(4096);
    if (!save_itable_blk) goto cleanup;
    ext2_read_block(fs, root_itable_blk, save_itable_blk);

    // Test: alloc_inode -> dirent_add -> verify -> dirent_del -> free_inode
    // alloc_inode sets the bitmap bit and initializes the inode table entry.
    // We don't save the post-alloc bitmap/itable state here -- free_inode below
    // will clear the bitmap bit, restoring it to the original state.
    // The inode table init data is harmless (bitmap says "free", will be
    // overwritten on next alloc of that inode number).
    //
    // What we DO need to save: superblock (counts mutated by alloc+free),
    // directory data blocks (modified by dirent_add/del), and root inode.
    save_sb = kmalloc(1024);
    if (!save_sb) goto cleanup;
    block_device_read(fs->dev, 2, 2, save_sb);

    uint32_t new_ino = alloc_inode(fs, EXT2_S_IFREG | 0644);
    if (new_ino == 0) { ret = -1; goto cleanup; }

    int add_ret = dirent_add(fs, dir_ino, "___test99", new_ino, 1);
    if (add_ret != 0) {
        free_inode(fs, new_ino);
        ret = -1;
        goto cleanup;
    }

    // Verify via ext2_find_dirent
    uint32_t found_ino, found_blk, found_off;
    uint8_t found_type;
    int find_ret = ext2_find_dirent(fs, dir_ino, "___test99",
                                    &found_ino, &found_type, &found_blk, &found_off);
    if (find_ret != 0 || found_ino != new_ino || found_type != 1) {
        // Cleanup then fail
        dirent_del(fs, dir_ino, "___test99");
        free_inode(fs, new_ino);
        ret = -1;
        goto cleanup;
    }

    // Delete
    dirent_del(fs, dir_ino, "___test99");
    free_inode(fs, new_ino);

    // Verify gone
    int find2 = ext2_find_dirent(fs, dir_ino, "___test99",
                                 &found_ino, &found_type, &found_blk, &found_off);
    if (find2 == 0) {
        ret = -1;  // should not exist
        goto cleanup;
    }

    // Restore: directory data blocks, root inode, superblock (counts).
    // Inode bitmap is already in the original state (free_inode cleared the bit).
    // Inode table init data is harmless (bitmap says "free").
    ext2_write_block(fs, first_phys, save_dir_blk);
    ext2_write_block(fs, root_itable_blk, save_itable_blk);
    block_device_write(fs->dev, 2, 2, save_sb);

cleanup:
    if (save_sb) kfree(save_sb);
    if (save_itable_blk) kfree(save_itable_blk);
    if (save_dir_blk) kfree(save_dir_blk);
    ext2_unlock(fs);
    return ret;
}

// Test write within existing file's i_size -- no block alloc needed.
// We write to byte offset 0 of an existing small file, then restore.
// NOTE: This selftest does raw block read/write under the ext2 lock
// (not via ext2_vfs_write) because the VFS write path would require a
// vfs_node_t which isn't available at selftest time.  The VFS write
// path is exercised by the user-mode systest in Task 19.
int ext2_selftest_write_read(void)
{
    ext2_fs_t *fs = ext2_selftest_get_fs();
    if (!fs) return 0;

    uint8_t *block_data = NULL, *save_data = NULL, *write_buf = NULL, *read_buf = NULL;
    int ret = 0;

    ext2_lock(fs);

    // Find a regular file in root directory
    uint32_t dir_ino = EXT2_ROOT_INO;
    ext2_inode_t dir_inode;
    ext2_read_inode(fs, dir_ino, &dir_inode);

    uint32_t test_ino = 0;
    uint32_t test_blk = 0;

    block_data = kmalloc(4096);
    if (!block_data) goto cleanup;

    for (uint32_t bi = 0; ; bi++) {
        uint32_t phys = ext2_bmap(fs, &dir_inode, bi);
        if (phys == 0) break;
        ext2_read_block(fs, phys, block_data);

        uint32_t off = 0;
        while (off < fs->block_size) {
            ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
            if (de->rec_len == 0) break;
            if (de->inode != 0 && de->file_type == 1 /* regular file */) {
                test_ino = de->inode;
                break;
            }
            off += de->rec_len;
        }
        if (test_ino) break;
    }

    if (test_ino == 0) goto cleanup;  // SKIP

    ext2_inode_t test_inode;
    ext2_read_inode(fs, test_ino, &test_inode);

    // Only test if file has data blocks we can restore
    if (test_inode.i_size < 16 || test_inode.i_block[0] == 0)
        goto cleanup;  // SKIP

    // Save data block and inode
    save_data = kmalloc(4096);
    write_buf = kmalloc(4096);
    read_buf = kmalloc(4096);
    if (!save_data || !write_buf || !read_buf) goto cleanup;
    ext2_read_block(fs, test_inode.i_block[0], save_data);

    // Write test data at offset 0 (within existing i_size)
    const char *test_str = "HELLO_WRITE_TEST";
    size_t test_len = strlen(test_str);
    if (test_len > test_inode.i_size) test_len = (size_t)test_inode.i_size;

    // Do a raw write via the VFS write -- but we're under lock.
    // Write directly to the block for the selftest.
    memcpy(write_buf, save_data, fs->block_size);
    memcpy(write_buf, test_str, test_len);
    ext2_write_block(fs, test_inode.i_block[0], write_buf);

    // Read back and verify
    ext2_read_block(fs, test_inode.i_block[0], read_buf);
    int match = (memcmp(read_buf, test_str, test_len) == 0);

    // Restore
    ext2_write_block(fs, test_inode.i_block[0], save_data);

    ret = match ? 0 : -1;

cleanup:
    if (read_buf) kfree(read_buf);
    if (write_buf) kfree(write_buf);
    if (save_data) kfree(save_data);
    if (block_data) kfree(block_data);
    ext2_unlock(fs);
    return ret;
}

// ext2_selftest_sparse_read — POSIX: reads from sparse holes return zeros.
//
// Bug under test: ext2_vfs_read() used to treat ext2_bmap() == 0 (a hole)
// as -EIO and abort the whole read with -1.  POSIX requires sparse reads
// to return zeros.  This regression was triggered when user programs grew
// .bss past a 4 KB file boundary, leaving ext2-debugfs to encode the
// intervening all-zero file blocks as holes — at which point sys_exec
// could no longer load the ELF and /bin/systest (etc.) stopped being
// runnable.
//
// Two cases exercised on the first regular file in the root directory:
//   A) hole in middle: i_block[0] = real, i_block[1] = 0, i_size = 8192.
//      A 8 KB read must return 8 KB and the second 4 KB must be zeros.
//   B) fully sparse:   i_block[*] = 0,                  i_size = 4096.
//      A 4 KB read must return 4 KB of zeros.
//
// The inode is restored before the test returns.
int ext2_selftest_sparse_read(void)
{
    ext2_fs_t *fs = ext2_selftest_get_fs();
    if (!fs) return 0;   // SKIP — ext2 not mounted

    uint8_t *block_data = kmalloc(4096);
    if (!block_data) return -1;

    uint32_t test_ino = 0;
    ext2_inode_t saved_inode;

    ext2_lock(fs);

    // Find the first regular file in the root directory.
    ext2_inode_t dir_inode;
    ext2_read_inode(fs, EXT2_ROOT_INO, &dir_inode);
    for (uint32_t bi = 0; ; bi++) {
        uint32_t phys = ext2_bmap(fs, &dir_inode, bi);
        if (phys == 0) break;
        ext2_read_block(fs, phys, block_data);
        uint32_t off = 0;
        while (off < fs->block_size) {
            ext2_dirent_t *de = (ext2_dirent_t *)(block_data + off);
            if (de->rec_len == 0) break;
            if (de->inode != 0 && de->file_type == 1 /* EXT2_FT_REG_FILE */) {
                test_ino = de->inode;
                break;
            }
            off += de->rec_len;
        }
        if (test_ino) break;
    }
    if (!test_ino) {
        kfree(block_data);
        ext2_unlock(fs);
        return 0;   // SKIP — no regular file in root
    }

    if (ext2_read_inode(fs, test_ino, &saved_inode) != 0) {
        kfree(block_data);
        ext2_unlock(fs);
        return -1;
    }
    if (saved_inode.i_block[0] == 0) {
        // Case A needs at least one real block to interleave with a hole.
        kfree(block_data);
        ext2_unlock(fs);
        return 0;
    }

    ext2_unlock(fs);

    // Acquire the ext2 mount for the synthetic vfs_node_t.
    vfs_node_t *root_node = vfs_lookup("/");
    if (!root_node || !root_node->mount || !root_node->mount->fs_data) {
        if (root_node) vfs_node_put(root_node);
        kfree(block_data);
        return 0;
    }

    uint8_t *buf = kmalloc(8192);
    if (!buf) {
        vfs_node_put(root_node);
        kfree(block_data);
        return -1;
    }

    // Synthetic node — ext2_vfs_read only dereferences mount, fs_data.
    vfs_node_t fake = {0};
    fake.i_ops = &ext2_iops;
    fake.f_ops = &ext2_fops;
    fake.fs_data = (void *)(uintptr_t)test_ino;
    fake.mount = root_node->mount;

    int fail = 0;

    // ===== Case A: hole in middle =====
    ext2_lock(fs);
    ext2_inode_t mod = saved_inode;
    mod.i_size = 8192;
    mod.i_blocks = 8;   // one block × (block_size / 512)
    for (int i = 1; i < 15; i++) mod.i_block[i] = 0;
    int wrc = ext2_write_inode(fs, test_ino, &mod);
    ext2_unlock(fs);
    if (wrc != 0) { fail = 1; goto cleanup; }

    memset(buf, 0xCC, 8192);   // sentinel — hole must overwrite
    int rc = ext2_fops.read(&fake, 0, 8192, buf);
    if (rc != 8192) { fail = 1; goto cleanup; }
    for (int i = 4096; i < 8192; i++) {
        if (buf[i] != 0) { fail = 1; goto cleanup; }
    }

    // ===== Case B: fully sparse =====
    ext2_lock(fs);
    mod.i_size = 4096;
    mod.i_blocks = 0;
    for (int i = 0; i < 15; i++) mod.i_block[i] = 0;
    wrc = ext2_write_inode(fs, test_ino, &mod);
    ext2_unlock(fs);
    if (wrc != 0) { fail = 1; goto cleanup; }

    memset(buf, 0xCC, 4096);
    rc = ext2_fops.read(&fake, 0, 4096, buf);
    if (rc != 4096) { fail = 1; goto cleanup; }
    for (int i = 0; i < 4096; i++) {
        if (buf[i] != 0) { fail = 1; goto cleanup; }
    }

cleanup:
    // Restore the original inode before returning.
    ext2_lock(fs);
    ext2_write_inode(fs, test_ino, &saved_inode);
    ext2_unlock(fs);

    kfree(buf);
    kfree(block_data);
    vfs_node_put(root_node);
    return fail ? -1 : 0;
}
#endif

#include <selftest/ktest.h>
#ifdef OS01_SELFTEST
KTEST_CASE_EX(fs, ext2_magic, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              ext2_selftest_magic);
KTEST_CASE_EX(fs, ext2_struct_sizes, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              ext2_selftest_struct_sizes);
KTEST_CASE_EX(fs, ext2_block_alloc, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              ext2_selftest_block_alloc);
KTEST_CASE_EX(fs, ext2_inode_alloc, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              ext2_selftest_inode_alloc);
KTEST_CASE_EX(fs, ext2_dirent_roundtrip, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              ext2_selftest_dirent_roundtrip);
KTEST_CASE_EX(fs, ext2_write_read, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              ext2_selftest_write_read);
KTEST_CASE_EX(fs, ext2_sparse_read, KTEST_PHASE_POST_DEVICES, KTEST_FLAG_X86_ONLY,
              ext2_selftest_sparse_read);
#endif
