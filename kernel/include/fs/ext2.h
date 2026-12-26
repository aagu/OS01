// kernel/include/fs/ext2.h
#ifndef _FS_EXT2_H
#define _FS_EXT2_H

#include <stdbool.h>
#include <stdint.h>
#include <block/blockdev.h>
#include <fs/vfs.h>
#include <sync/mutex.h>

// ── Constants ──────────────────────────────────────────
#define EXT2_SB_OFFSET      1024
#define EXT2_MAGIC          0xEF53
#define EXT2_ROOT_INO       2
#define EXT2_S_IFREG        0x8000
#define EXT2_S_IFDIR        0x4000

/* ext2 dirent file_type values (per ext2 on-disk spec) */
#define EXT2_FT_UNKNOWN     0
#define EXT2_FT_REG_FILE    1
#define EXT2_FT_DIR         2
#define EXT2_FT_CHRDEV      3
#define EXT2_FT_BLKDEV      4
#define EXT2_FT_FIFO        5
#define EXT2_FT_SOCK        6
#define EXT2_FT_SYMLINK     7

// ── On-disk superblock (first 264 meaningful bytes of 1024-byte block) ──
typedef struct __attribute__((packed)) {
    uint32_t s_inodes_count;
    uint32_t s_blocks_count;
    uint32_t s_r_blocks_count;
    uint32_t s_free_blocks_count;
    uint32_t s_free_inodes_count;
    uint32_t s_first_data_block;
    uint32_t s_log_block_size;
    uint32_t s_log_frag_size;
    uint32_t s_blocks_per_group;
    uint32_t s_frags_per_group;
    uint32_t s_inodes_per_group;
    uint32_t s_mtime;
    uint32_t s_wtime;
    uint16_t s_mnt_count;
    uint16_t s_max_mnt_count;
    uint16_t s_magic;
    uint16_t s_state;
    uint16_t s_errors;
    uint16_t s_minor_rev_level;
    uint32_t s_lastcheck;
    uint32_t s_checkinterval;
    uint32_t s_creator_os;
    uint32_t s_rev_level;
    uint16_t s_def_resuid;
    uint16_t s_def_resgid;
    // Revision 1 fields (offset 84):
    uint32_t s_first_ino;
    uint16_t s_inode_size;
    uint16_t s_block_group_nr;
    uint32_t s_feature_compat;
    uint32_t s_feature_incompat;
    uint32_t s_feature_ro_compat;
    uint8_t  s_uuid[16];
    char     s_volume_name[16];
    char     s_last_mounted[64];
    uint32_t s_algo_bitmap;
} ext2_superblock_t;

// ── Block Group Descriptor (32 bytes) ──────────────────
typedef struct __attribute__((packed)) {
    uint32_t bg_block_bitmap;
    uint32_t bg_inode_bitmap;
    uint32_t bg_inode_table;
    uint16_t bg_free_blocks_count;
    uint16_t bg_free_inodes_count;
    uint16_t bg_used_dirs_count;
    uint16_t bg_pad;
    uint8_t  bg_reserved[12];
} ext2_bgdesc_t;

// ── Inode (first 128 bytes) ─────────────────────────────
typedef struct __attribute__((packed)) {
    uint16_t i_mode;
    uint16_t i_uid;
    uint32_t i_size;
    uint32_t i_atime;
    uint32_t i_ctime;
    uint32_t i_mtime;
    uint32_t i_dtime;
    uint16_t i_gid;
    uint16_t i_links_count;
    uint32_t i_blocks;
    uint32_t i_flags;
    uint32_t i_osd1;
    uint32_t i_block[15];
    uint32_t i_generation;
    uint32_t i_file_acl;
    uint32_t i_dir_acl;
    uint32_t i_faddr;
} ext2_inode_t;

// ── Directory Entry (variable-length, rec_len linked list) ──
typedef struct __attribute__((packed)) {
    uint32_t inode;
    uint16_t rec_len;
    uint8_t  name_len;
    uint8_t  file_type;
    char     name[];        // name_len bytes, no NUL terminator guaranteed
} ext2_dirent_t;

// ── Runtime filesystem context ─────────────────────────
#define EXT2_MAX_ORPHANS 64

typedef struct {
    uint32_t ino;
    uint8_t  state; // 0 = unused, 1 = orphaned_pending, 2 = reclaiming
} ext2_orphan_slot_t;

typedef struct {
    block_device_t    *dev;
    uint32_t           block_size;
    uint32_t           sectors_per_block;
    uint32_t           inodes_per_group;
    uint32_t           blocks_per_group;
    uint32_t           num_block_groups;
    uint32_t           inode_size;
    ext2_bgdesc_t     *bgdesc_table;
    mutex_t           lock;         // scheduler-backed per-mount lock (ARCH-6)
    ext2_superblock_t  sb_raw;              // cached superblock prefix for writeback
    uint8_t            sb_tail[1024 - sizeof(ext2_superblock_t)]; // preserved superblock tail
    uint32_t           bgdesc_block;         // bgdesc table start block number
    uint32_t           bgdesc_table_blocks;  // number of blocks in bgdesc table
    ext2_orphan_slot_t orphans[EXT2_MAX_ORPHANS];
#ifdef OS01_HOST_TEST
    uint32_t           test_reclaim_count;
#endif
} ext2_fs_t;

// ── API ────────────────────────────────────────────────
int ext2_register_fs(void);
int ext2_init(block_device_t *dev, ext2_fs_t **out_fs);
extern const vfs_inode_ops_t ext2_iops;
extern const vfs_file_ops_t  ext2_fops;

// ── Symlink fault injection (selftest only) ────────────
// Declared unconditionally because kernel/selftest/symlink_selftest.c is
// compiled in ordinary kernel builds too (kernel/Makefile globs test/*.c).
// Only under KERNEL_SELFTEST=1 does the setter do anything and do the
// ext2_vfs_symlink() I/O steps consult the selector; in normal builds the
// setter is a no-op and every injection point folds away to the plain call.
enum ext2_symlink_test_fault {
    EXT2_SYMLINK_TEST_NONE,
    EXT2_SYMLINK_TEST_FIND_DIRENT,
    EXT2_SYMLINK_TEST_READ_INODE,
    EXT2_SYMLINK_TEST_WRITE_BLOCK,
    EXT2_SYMLINK_TEST_WRITE_INODE,
    EXT2_SYMLINK_TEST_DIRENT_ADD,
};

void ext2_symlink_test_set_fault(enum ext2_symlink_test_fault fault);

#ifdef OS01_HOST_TEST
void ext2_test_write_fault(uint32_t fail_chunk, bool fail_inode);
void ext2_test_fail_rename_lookup(bool enable);
#endif

#endif
