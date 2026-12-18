/* hosttests/mock/ext2_fsck_checker.c
 *
 * Pure-C in-process ext2 Tier-1 / Tier-2 consistency checker and production
 * VFS remount-and-walk verifier.
 */
#include "ext2_fsck_checker.h"

#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <block/bcache.h>
#include <block/blockdev.h>
#include <fs/ext2.h>
#include <fs/vfs.h>

#define EXT2_S_IFMT   0xF000u
#define EXT2_S_IFLNK  0xA000u
#define EXT2_S_IFCHR  0x2000u
#define EXT2_S_IFBLK  0x6000u
#define EXT2_S_IFIFO  0x1000u
#define EXT2_S_IFSOCK 0xC000u

typedef struct {
    const uint8_t       *img;
    size_t               img_bytes;
    ext2_check_mode_t    mode;
    ext2_check_report_t *rep;

    ext2_superblock_t    sb;
    uint32_t             block_size;
    uint32_t             inode_size;
    uint32_t             num_groups;
    uint32_t             first_data_block;
    uint32_t             bgdesc_block;
    uint32_t             bgdesc_blocks;
    uint32_t             first_ino;
    const ext2_bgdesc_t *bgs;

    uint8_t             *is_meta_block;
    uint32_t            *block_owner;
    uint8_t             *inode_reachable;
    uint8_t             *dir_visited;
    uint8_t             *in_ancestor;
    uint32_t            *actual_refs;
    uint32_t            *dir_dotdot;
    uint32_t            *dir_parent_cnt;
    uint32_t            *dir_first_parent;

    uint32_t            *edge_parent;
    uint32_t            *edge_child;
    uint32_t             edge_count;
    uint32_t             edge_cap;
} chk_ctx_t;

static void chk_err(chk_ctx_t *c, int tier, const char *fmt, ...)
{
    if (tier == 1)
        c->rep->tier1_errors++;
    else
        c->rep->tier2_errors++;

    if (c->rep->first_err[0] == '\0') {
        va_list ap;
        va_start(ap, fmt);
        vsnprintf(c->rep->first_err, sizeof(c->rep->first_err), fmt, ap);
        va_end(ap);
    }
}

static inline const uint8_t *blk_ptr(const chk_ctx_t *c, uint32_t blk)
{
    size_t off = (size_t)blk * c->block_size;
    if (off + c->block_size > c->img_bytes)
        return NULL;
    return c->img + off;
}

static int block_bitmap_get(const chk_ctx_t *c, uint32_t blk)
{
    if (blk < c->first_data_block || blk >= c->sb.s_blocks_count)
        return -1;
    uint32_t rel = blk - c->first_data_block;
    uint32_t g = rel / c->sb.s_blocks_per_group;
    uint32_t bit = rel % c->sb.s_blocks_per_group;
    if (g >= c->num_groups)
        return -1;
    const uint8_t *bm = blk_ptr(c, c->bgs[g].bg_block_bitmap);
    if (!bm || (bit / 8u) >= c->block_size)
        return -1;
    return (bm[bit / 8u] >> (bit % 8u)) & 1u;
}

static int inode_bitmap_get(const chk_ctx_t *c, uint32_t ino)
{
    if (ino == 0 || ino > c->sb.s_inodes_count)
        return -1;
    uint32_t g = (ino - 1u) / c->sb.s_inodes_per_group;
    uint32_t bit = (ino - 1u) % c->sb.s_inodes_per_group;
    if (g >= c->num_groups)
        return -1;
    const uint8_t *bm = blk_ptr(c, c->bgs[g].bg_inode_bitmap);
    if (!bm || (bit / 8u) >= c->block_size)
        return -1;
    return (bm[bit / 8u] >> (bit % 8u)) & 1u;
}

static const ext2_inode_t *get_inode(const chk_ctx_t *c, uint32_t ino)
{
    if (ino == 0 || ino > c->sb.s_inodes_count)
        return NULL;
    uint32_t g = (ino - 1u) / c->sb.s_inodes_per_group;
    uint32_t idx = (ino - 1u) % c->sb.s_inodes_per_group;
    if (g >= c->num_groups)
        return NULL;
    size_t tbl_off = (size_t)c->bgs[g].bg_inode_table * c->block_size;
    size_t off = tbl_off + (size_t)idx * c->inode_size;
    if (off + sizeof(ext2_inode_t) > c->img_bytes)
        return NULL;
    return (const ext2_inode_t *)(c->img + off);
}

static uint8_t mode_to_ft(uint16_t mode)
{
    switch (mode & EXT2_S_IFMT) {
    case EXT2_S_IFREG:  return EXT2_FT_REG_FILE;
    case EXT2_S_IFDIR:  return EXT2_FT_DIR;
    case EXT2_S_IFLNK:  return EXT2_FT_SYMLINK;
    case EXT2_S_IFCHR:  return EXT2_FT_CHRDEV;
    case EXT2_S_IFBLK:  return EXT2_FT_BLKDEV;
    case EXT2_S_IFIFO:  return EXT2_FT_FIFO;
    case EXT2_S_IFSOCK: return EXT2_FT_SOCK;
    default:            return EXT2_FT_UNKNOWN;
    }
}

static int record_dir_edge(chk_ctx_t *c, uint32_t parent, uint32_t child)
{
    if (c->edge_count == c->edge_cap) {
        uint32_t ncap = c->edge_cap ? c->edge_cap * 2u : 64u;
        uint32_t *np = (uint32_t *)realloc(c->edge_parent, (size_t)ncap * sizeof(uint32_t));
        uint32_t *nc = (uint32_t *)realloc(c->edge_child, (size_t)ncap * sizeof(uint32_t));
        if (!np || !nc) {
            free(np);
            free(nc);
            return -ENOMEM;
        }
        c->edge_parent = np;
        c->edge_child = nc;
        c->edge_cap = ncap;
    }
    c->edge_parent[c->edge_count] = parent;
    c->edge_child[c->edge_count] = child;
    c->edge_count++;
    return 0;
}

static void claim_block(chk_ctx_t *c, uint32_t ino, uint32_t blk, const char *kind)
{
    if (blk == 0)
        return;
    if (blk < c->first_data_block || blk >= c->sb.s_blocks_count) {
        chk_err(c, 1, "T1-BMAP-ALLOC: ino=%u %s blk=%u out of range [0..%u)",
                ino, kind, blk, c->sb.s_blocks_count);
        return;
    }
    if (c->is_meta_block[blk]) {
        chk_err(c, 1, "T1-BMAP-ALLOC: ino=%u %s blk=%u overlaps metadata", ino, kind, blk);
        return;
    }
    if (block_bitmap_get(c, blk) != 1) {
        chk_err(c, 1, "T1-BMAP-ALLOC: ino=%u %s blk=%u bitmap bit is 0", ino, kind, blk);
    }
    if (c->block_owner[blk] != 0) {
        chk_err(c, 1, "T1-NO-XLINK: blk=%u claimed by both ino=%u and ino=%u",
                blk, c->block_owner[blk], ino);
        return;
    }
    c->block_owner[blk] = ino;
}

static void walk_indirect_blocks(chk_ctx_t *c, uint32_t ino, uint32_t blk, int depth)
{
    if (blk == 0)
        return;
    claim_block(c, ino, blk, depth == 0 ? "data" : "indirect");
    if (depth == 0)
        return;
    if (blk < c->first_data_block || blk >= c->sb.s_blocks_count)
        return;
    const uint8_t *raw = blk_ptr(c, blk);
    if (!raw)
        return;
    uint32_t ptrs = c->block_size / 4u;
    const uint32_t *entries = (const uint32_t *)raw;
    for (uint32_t i = 0; i < ptrs; i++) {
        if (entries[i] != 0)
            walk_indirect_blocks(c, ino, entries[i], depth - 1);
    }
}

static void check_inode_blocks(chk_ctx_t *c, uint32_t ino, const ext2_inode_t *in)
{
    uint16_t fmt = in->i_mode & EXT2_S_IFMT;
    if (fmt == EXT2_S_IFLNK) {
        if (in->i_blocks == 0)
            return;
        if (in->i_block[0] != 0)
            claim_block(c, ino, in->i_block[0], "symlink");
        return;
    }
    if (fmt != EXT2_S_IFREG && fmt != EXT2_S_IFDIR)
        return;

    for (uint32_t i = 0; i < 12u; i++) {
        if (in->i_block[i] != 0)
            claim_block(c, ino, in->i_block[i], "direct");
    }
    if (in->i_block[12] != 0)
        walk_indirect_blocks(c, ino, in->i_block[12], 1);
    if (in->i_block[13] != 0)
        walk_indirect_blocks(c, ino, in->i_block[13], 2);
    if (in->i_block[14] != 0)
        walk_indirect_blocks(c, ino, in->i_block[14], 3);
}

static uint32_t dir_logical_to_phys(const chk_ctx_t *c, const ext2_inode_t *in, uint32_t lblk)
{
    if (lblk < 12u)
        return in->i_block[lblk];
    uint32_t ptrs = c->block_size / 4u;
    if (lblk < 12u + ptrs && in->i_block[12] != 0 &&
        in->i_block[12] < c->sb.s_blocks_count) {
        const uint8_t *raw = blk_ptr(c, in->i_block[12]);
        if (!raw)
            return 0;
        return ((const uint32_t *)raw)[lblk - 12u];
    }
    return 0;
}

typedef struct {
    const char *name;
    uint8_t     len;
} seen_name_t;

static void walk_directory(chk_ctx_t *c, uint32_t dir_ino, int depth)
{
    if (depth > 128) {
        chk_err(c, 1, "T1-DIR: directory recursion depth exceeded at ino=%u", dir_ino);
        return;
    }
    if (c->in_ancestor[dir_ino]) {
        chk_err(c, 1, "T1-DIR: directory cycle detected at ino=%u", dir_ino);
        return;
    }
    if (c->dir_visited[dir_ino])
        return;

    const ext2_inode_t *din = get_inode(c, dir_ino);
    if (!din) {
        chk_err(c, 1, "T1-DANGLE: unreadable directory inode=%u", dir_ino);
        return;
    }
    if ((din->i_mode & EXT2_S_IFMT) != EXT2_S_IFDIR) {
        chk_err(c, 1, "T1-DIR: ino=%u is not a directory (mode=0x%x)", dir_ino, din->i_mode);
        return;
    }

    c->dir_visited[dir_ino] = 1u;
    c->in_ancestor[dir_ino] = 1u;
    c->inode_reachable[dir_ino] = 1u;

    uint32_t num_blks = (din->i_size + c->block_size - 1u) / c->block_size;
    if (num_blks == 0) {
        chk_err(c, 1, "T1-DIR: directory ino=%u has i_size == 0", dir_ino);
        c->in_ancestor[dir_ino] = 0u;
        return;
    }

    seen_name_t *names = NULL;
    uint32_t name_count = 0, name_cap = 0;

    uint32_t *child_dirs = NULL;
    uint32_t child_dir_count = 0, child_dir_cap = 0;

    bool found_dot = false;
    bool found_dotdot = false;
    uint32_t entry_ordinal = 0;

    for (uint32_t lb = 0; lb < num_blks; lb++) {
        uint32_t phys = dir_logical_to_phys(c, din, lb);
        if (phys == 0 || phys >= c->sb.s_blocks_count) {
            chk_err(c, 1, "T1-DIR: dir ino=%u lblk=%u has invalid phys=%u",
                    dir_ino, lb, phys);
            continue;
        }
        const uint8_t *blk = blk_ptr(c, phys);
        if (!blk) {
            chk_err(c, 1, "T1-DIR: dir ino=%u phys=%u out of image", dir_ino, phys);
            continue;
        }

        uint32_t off = 0;
        while (off < c->block_size) {
            if (off + 8u > c->block_size) {
                chk_err(c, 1, "T1-DIR: dir ino=%u blk=%u truncated header at off=%u",
                        dir_ino, phys, off);
                break;
            }
            const ext2_dirent_t *de = (const ext2_dirent_t *)(blk + off);
            uint16_t rlen = de->rec_len;
            if (rlen < 8u || (rlen & 3u) != 0u || off + rlen > c->block_size) {
                chk_err(c, 1, "T1-DIR: dir ino=%u blk=%u bad rec_len=%u at off=%u",
                        dir_ino, phys, rlen, off);
                break;
            }
            if (de->inode != 0) {
                uint32_t min_len = ((8u + de->name_len) + 3u) & ~3u;
                if (de->name_len == 0 || rlen < min_len) {
                    chk_err(c, 1, "T1-DIR: dir ino=%u blk=%u bad name_len=%u rec_len=%u at off=%u",
                            dir_ino, phys, de->name_len, rlen, off);
                    off += rlen;
                    continue;
                }

                for (uint32_t ni = 0; ni < name_count; ni++) {
                    if (names[ni].len == de->name_len &&
                        memcmp(names[ni].name, de->name, de->name_len) == 0) {
                        chk_err(c, 1, "T1-DIR: duplicate name '%.*s' in dir ino=%u",
                                (int)de->name_len, de->name, dir_ino);
                        break;
                    }
                }
                if (name_count == name_cap) {
                    uint32_t nc = name_cap ? name_cap * 2u : 32u;
                    seen_name_t *nn = (seen_name_t *)realloc(names, (size_t)nc * sizeof(seen_name_t));
                    if (nn) {
                        names = nn;
                        name_cap = nc;
                    }
                }
                if (name_count < name_cap) {
                    names[name_count].name = de->name;
                    names[name_count].len = de->name_len;
                    name_count++;
                }

                uint32_t tino = de->inode;
                if (tino > c->sb.s_inodes_count) {
                    chk_err(c, 1, "T1-DANGLE: dir ino=%u entry '%.*s' ino=%u > s_inodes_count=%u",
                            dir_ino, (int)de->name_len, de->name, tino, c->sb.s_inodes_count);
                    off += rlen;
                    entry_ordinal++;
                    continue;
                }
                if (inode_bitmap_get(c, tino) != 1) {
                    chk_err(c, 1, "T1-DANGLE: dir ino=%u entry '%.*s' ino=%u inode_bitmap=0",
                            dir_ino, (int)de->name_len, de->name, tino);
                }
                const ext2_inode_t *tin = get_inode(c, tino);
                if (!tin || tin->i_mode == 0 || tin->i_links_count == 0 || tin->i_dtime != 0) {
                    chk_err(c, 1, "T1-DANGLE: dir ino=%u entry '%.*s' ino=%u invalid inode "
                                  "(mode=0x%x links=%u dtime=%u)",
                            dir_ino, (int)de->name_len, de->name, tino,
                            tin ? tin->i_mode : 0,
                            tin ? tin->i_links_count : 0,
                            tin ? tin->i_dtime : 0);
                } else {
                    uint8_t expected_ft = mode_to_ft(tin->i_mode);
                    if (de->file_type == EXT2_FT_UNKNOWN) {
                        if (c->mode == EXT2_CHK_CLEAN) {
                            chk_err(c, 1, "T1-DANGLE: EXT2_FT_UNKNOWN in CLEAN mode at dir=%u '%.*s'",
                                    dir_ino, (int)de->name_len, de->name);
                        }
                    } else if (de->file_type != expected_ft) {
                        chk_err(c, 1, "T1-DANGLE: dir=%u '%.*s' file_type=%u != mode_ft=%u",
                                dir_ino, (int)de->name_len, de->name, de->file_type, expected_ft);
                    }
                }

                c->actual_refs[tino]++;
                c->inode_reachable[tino] = 1u;

                bool is_dot = (de->name_len == 1u && de->name[0] == '.');
                bool is_dotdot = (de->name_len == 2u && de->name[0] == '.' && de->name[1] == '.');

                if (lb == 0 && entry_ordinal == 0) {
                    if (!is_dot || tino != dir_ino) {
                        chk_err(c, 1, "T1-DIR: dir ino=%u first entry is not '.' -> self", dir_ino);
                    }
                    found_dot = true;
                } else if (lb == 0 && entry_ordinal == 1) {
                    if (!is_dotdot) {
                        chk_err(c, 1, "T1-DIR: dir ino=%u second entry is not '..'", dir_ino);
                    }
                    c->dir_dotdot[dir_ino] = tino;
                    found_dotdot = true;
                } else if (!is_dot && !is_dotdot) {
                    if (tin && (tin->i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR) {
                        if (c->in_ancestor[tino]) {
                            chk_err(c, 1, "T1-DIR: ancestor cycle %u -> %u", dir_ino, tino);
                        } else {
                            c->dir_parent_cnt[tino]++;
                            if (c->dir_first_parent[tino] == 0)
                                c->dir_first_parent[tino] = dir_ino;
                            (void)record_dir_edge(c, dir_ino, tino);

                            if (child_dir_count == child_dir_cap) {
                                uint32_t nc = child_dir_cap ? child_dir_cap * 2u : 16u;
                                uint32_t *nd = (uint32_t *)realloc(child_dirs, (size_t)nc * sizeof(uint32_t));
                                if (nd) {
                                    child_dirs = nd;
                                    child_dir_cap = nc;
                                }
                            }
                            if (child_dir_count < child_dir_cap)
                                child_dirs[child_dir_count++] = tino;
                        }
                    }
                }
                entry_ordinal++;
            }
            off += rlen;
        }
        if (off != c->block_size) {
            chk_err(c, 1, "T1-DIR: dir ino=%u blk=%u rec_len sum=%u != block_size=%u",
                    dir_ino, phys, off, c->block_size);
        }
    }

    if (!found_dot || !found_dotdot) {
        chk_err(c, 1, "T1-DIR: dir ino=%u missing '.' or '..'", dir_ino);
    }

    free(names);

    for (uint32_t i = 0; i < child_dir_count; i++) {
        walk_directory(c, child_dirs[i], depth + 1);
    }

    free(child_dirs);
    c->in_ancestor[dir_ino] = 0u;
}

int ext2_check_image(const uint8_t *img,
                     size_t img_bytes,
                     ext2_check_mode_t mode,
                     uint32_t max_leaked_inodes,
                     uint32_t max_leaked_blocks,
                     ext2_check_report_t *out)
{
    ext2_check_report_t local_rep;
    ext2_check_report_t *rep = out ? out : &local_rep;
    memset(rep, 0, sizeof(*rep));

    if (!img || img_bytes < 2048u) {
        rep->tier1_errors = 1;
        snprintf(rep->first_err, sizeof(rep->first_err), "T1-SB: image too small (%zu)", img_bytes);
        return -1;
    }

    chk_ctx_t c;
    memset(&c, 0, sizeof(c));
    c.img = img;
    c.img_bytes = img_bytes;
    c.mode = mode;
    c.rep = rep;

    memcpy(&c.sb, img + EXT2_SB_OFFSET, sizeof(c.sb));
    if (c.sb.s_magic != EXT2_MAGIC) {
        chk_err(&c, 1, "T1-SB: bad magic 0x%x", c.sb.s_magic);
        return -1;
    }
    if (c.sb.s_log_block_size > 2u) {
        chk_err(&c, 1, "T1-SB: unsupported s_log_block_size=%u", c.sb.s_log_block_size);
        return -1;
    }
    c.block_size = 1024u << c.sb.s_log_block_size;
    uint32_t expected_fdb = (c.block_size == 1024u) ? 1u : 0u;
    if (c.sb.s_first_data_block != expected_fdb) {
        chk_err(&c, 1, "T1-SB: s_first_data_block=%u != expected=%u",
                c.sb.s_first_data_block, expected_fdb);
        return -1;
    }
    c.first_data_block = c.sb.s_first_data_block;
    c.inode_size = (c.sb.s_rev_level >= 1u && c.sb.s_inode_size >= 128u)
                       ? c.sb.s_inode_size
                       : 128u;
    c.first_ino = (c.sb.s_rev_level >= 1u && c.sb.s_first_ino >= 11u)
                      ? c.sb.s_first_ino
                      : 11u;

    if (c.sb.s_blocks_count == 0 || c.sb.s_inodes_count < 2u ||
        c.sb.s_blocks_per_group == 0 || c.sb.s_inodes_per_group == 0 ||
        (size_t)c.sb.s_blocks_count * c.block_size > img_bytes) {
        chk_err(&c, 1, "T1-SB: invalid geometry blks=%u inos=%u bpg=%u ipg=%u",
                c.sb.s_blocks_count, c.sb.s_inodes_count,
                c.sb.s_blocks_per_group, c.sb.s_inodes_per_group);
        return -1;
    }

    uint32_t data_blks = c.sb.s_blocks_count - c.first_data_block;
    c.num_groups = (data_blks + c.sb.s_blocks_per_group - 1u) / c.sb.s_blocks_per_group;
    uint32_t igroups = (c.sb.s_inodes_count + c.sb.s_inodes_per_group - 1u) / c.sb.s_inodes_per_group;
    if (c.num_groups == 0 || c.num_groups != igroups) {
        chk_err(&c, 1, "T1-SB: group count mismatch bg=%u ig=%u", c.num_groups, igroups);
        return -1;
    }

    c.bgdesc_block = c.first_data_block + 1u;
    c.bgdesc_blocks = (c.num_groups * (uint32_t)sizeof(ext2_bgdesc_t) + c.block_size - 1u) / c.block_size;
    if (c.bgdesc_block + c.bgdesc_blocks > c.sb.s_blocks_count) {
        chk_err(&c, 1, "T1-SB: bgdesc table exceeds s_blocks_count");
        return -1;
    }
    c.bgs = (const ext2_bgdesc_t *)blk_ptr(&c, c.bgdesc_block);
    if (!c.bgs) {
        chk_err(&c, 1, "T1-SB: bgdesc block out of image");
        return -1;
    }

    c.is_meta_block    = (uint8_t *)calloc(c.sb.s_blocks_count, 1);
    c.block_owner      = (uint32_t *)calloc(c.sb.s_blocks_count, sizeof(uint32_t));
    c.inode_reachable  = (uint8_t *)calloc(c.sb.s_inodes_count + 1u, 1);
    c.dir_visited      = (uint8_t *)calloc(c.sb.s_inodes_count + 1u, 1);
    c.in_ancestor      = (uint8_t *)calloc(c.sb.s_inodes_count + 1u, 1);
    c.actual_refs      = (uint32_t *)calloc(c.sb.s_inodes_count + 1u, sizeof(uint32_t));
    c.dir_dotdot       = (uint32_t *)calloc(c.sb.s_inodes_count + 1u, sizeof(uint32_t));
    c.dir_parent_cnt   = (uint32_t *)calloc(c.sb.s_inodes_count + 1u, sizeof(uint32_t));
    c.dir_first_parent = (uint32_t *)calloc(c.sb.s_inodes_count + 1u, sizeof(uint32_t));

    if (!c.is_meta_block || !c.block_owner || !c.inode_reachable ||
        !c.dir_visited || !c.in_ancestor || !c.actual_refs ||
        !c.dir_dotdot || !c.dir_parent_cnt || !c.dir_first_parent) {
        chk_err(&c, 1, "T1-SB: checker OOM");
        goto cleanup;
    }

    c.is_meta_block[c.first_data_block] = 1u;
    for (uint32_t b = 0; b < c.bgdesc_blocks; b++)
        c.is_meta_block[c.bgdesc_block + b] = 1u;

    uint32_t itbl_blks = (c.sb.s_inodes_per_group * c.inode_size + c.block_size - 1u) / c.block_size;
    for (uint32_t g = 0; g < c.num_groups; g++) {
        uint32_t bb = c.bgs[g].bg_block_bitmap;
        uint32_t ib = c.bgs[g].bg_inode_bitmap;
        uint32_t it = c.bgs[g].bg_inode_table;
        if (bb < c.first_data_block || bb >= c.sb.s_blocks_count ||
            ib < c.first_data_block || ib >= c.sb.s_blocks_count ||
            it < c.first_data_block || it + itbl_blks > c.sb.s_blocks_count) {
            chk_err(&c, 1, "T1-SB: group %u metadata out of range (bb=%u ib=%u it=%u)",
                    g, bb, ib, it);
            goto cleanup;
        }
        if (c.is_meta_block[bb] || c.is_meta_block[ib]) {
            chk_err(&c, 1, "T1-SB: group %u bitmap overlaps other metadata", g);
            goto cleanup;
        }
        c.is_meta_block[bb] = 1u;
        c.is_meta_block[ib] = 1u;
        for (uint32_t b = 0; b < itbl_blks; b++) {
            if (c.is_meta_block[it + b]) {
                chk_err(&c, 1, "T1-SB: group %u inode table overlaps other metadata", g);
                goto cleanup;
            }
            c.is_meta_block[it + b] = 1u;
        }
    }

    if (inode_bitmap_get(&c, EXT2_ROOT_INO) != 1) {
        chk_err(&c, 1, "T1-DANGLE: root inode 2 bitmap bit is 0");
    }
    walk_directory(&c, EXT2_ROOT_INO, 0);

    for (uint32_t ino = 1u; ino <= c.sb.s_inodes_count; ino++) {
        if (!c.dir_visited[ino])
            continue;
        if (ino == EXT2_ROOT_INO) {
            if (c.dir_dotdot[ino] != EXT2_ROOT_INO)
                chk_err(&c, 1, "T1-DIR: root '..'=%u != 2", c.dir_dotdot[ino]);
            continue;
        }
        if (c.mode == EXT2_CHK_CLEAN) {
            if (c.dir_parent_cnt[ino] != 1u) {
                chk_err(&c, 1, "T1-DIR: dir ino=%u has %u parents in CLEAN mode",
                        ino, c.dir_parent_cnt[ino]);
            } else if (c.dir_dotdot[ino] != c.dir_first_parent[ino]) {
                chk_err(&c, 1, "T1-DIR: dir ino=%u '..'=%u != parent=%u",
                        ino, c.dir_dotdot[ino], c.dir_first_parent[ino]);
            }
        } else {
            bool matched = false;
            for (uint32_t e = 0; e < c.edge_count; e++) {
                if (c.edge_child[e] == ino && c.edge_parent[e] == c.dir_dotdot[ino]) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                chk_err(&c, 1, "T1-DIR: dir ino=%u '..'=%u matches no parent",
                        ino, c.dir_dotdot[ino]);
            }
        }
    }

    for (uint32_t ino = 1u; ino <= c.sb.s_inodes_count; ino++) {
        if (!c.inode_reachable[ino])
            continue;
        rep->reachable_inodes++;
        const ext2_inode_t *in = get_inode(&c, ino);
        if (!in)
            continue;
        if ((in->i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR)
            rep->reachable_dirs++;

        check_inode_blocks(&c, ino, in);

        if (in->i_links_count < c.actual_refs[ino]) {
            chk_err(&c, 1, "T1-LINK-LOWER: ino=%u i_links_count=%u < actual_dir_refs=%u",
                    ino, in->i_links_count, c.actual_refs[ino]);
        }
        if (mode == EXT2_CHK_CLEAN && in->i_links_count != c.actual_refs[ino]) {
            chk_err(&c, 2, "T2-LINK-EXACT: ino=%u i_links_count=%u != actual_dir_refs=%u",
                    ino, in->i_links_count, c.actual_refs[ino]);
        }
    }

    for (uint32_t ino = 1u; ino <= c.sb.s_inodes_count; ino++) {
        bool is_reserved = (ino < c.first_ino && ino != EXT2_ROOT_INO);
        int bit = inode_bitmap_get(&c, ino);
        if (bit == 1 && !c.inode_reachable[ino] && !is_reserved) {
            rep->leaked_inodes++;
            if (mode == EXT2_CHK_CLEAN) {
                chk_err(&c, 2, "T2-BITMAP-EXACT: orphan/leaked inode=%u", ino);
            }
        }
        if (mode == EXT2_CHK_CLEAN && bit == 0 && !is_reserved) {
            const ext2_inode_t *in = get_inode(&c, ino);
            if (in) {
                if (in->i_mode == 0) {
                    if (in->i_dtime != 0)
                        chk_err(&c, 2, "T2-LINK-EXACT: unused ino=%u has i_dtime=%u", ino, in->i_dtime);
                } else {
                    bool blocks_clear = true;
                    for (int bi = 0; bi < 15; bi++) {
                        if (in->i_block[bi] != 0) {
                            blocks_clear = false;
                            break;
                        }
                    }
                    if (in->i_links_count != 0 || in->i_blocks != 0 ||
                        !blocks_clear || in->i_dtime == 0) {
                        chk_err(&c, 2, "T2-LINK-EXACT: deleted ino=%u dirty "
                                       "(links=%u blocks=%u dtime=%u)",
                                ino, in->i_links_count, in->i_blocks, in->i_dtime);
                    }
                }
            }
        }
    }

    for (uint32_t blk = c.first_data_block; blk < c.sb.s_blocks_count; blk++) {
        int bit = block_bitmap_get(&c, blk);
        if (c.is_meta_block[blk]) {
            if (mode == EXT2_CHK_CLEAN && bit != 1) {
                chk_err(&c, 2, "T2-BITMAP-EXACT: metadata blk=%u bitmap bit is 0", blk);
            }
        } else if (bit == 1 && c.block_owner[blk] == 0) {
            rep->leaked_blocks++;
            if (mode == EXT2_CHK_CLEAN) {
                chk_err(&c, 2, "T2-BITMAP-EXACT: leaked block=%u", blk);
            }
        }
    }

    if (mode == EXT2_CHK_CRASH) {
        if (rep->leaked_inodes > max_leaked_inodes) {
            chk_err(&c, 1, "T1-LEAK-BOUND: leaked_inodes=%u > max=%u",
                    rep->leaked_inodes, max_leaked_inodes);
        }
        if (rep->leaked_blocks > max_leaked_blocks) {
            chk_err(&c, 1, "T1-LEAK-BOUND: leaked_blocks=%u > max=%u",
                    rep->leaked_blocks, max_leaked_blocks);
        }
    }

    if (mode == EXT2_CHK_CLEAN) {
        uint32_t total_free_blocks = 0;
        uint32_t total_free_inodes = 0;

        for (uint32_t g = 0; g < c.num_groups; g++) {
            uint32_t g_blk_start = c.first_data_block + g * c.sb.s_blocks_per_group;
            uint32_t g_blk_end = g_blk_start + c.sb.s_blocks_per_group;
            if (g_blk_end > c.sb.s_blocks_count)
                g_blk_end = c.sb.s_blocks_count;

            uint32_t free_blks = 0;
            for (uint32_t blk = g_blk_start; blk < g_blk_end; blk++) {
                if (block_bitmap_get(&c, blk) == 0)
                    free_blks++;
            }
            if (free_blks != c.bgs[g].bg_free_blocks_count) {
                chk_err(&c, 2, "T2-COUNTERS: group %u bg_free_blocks=%u != actual=%u",
                        g, c.bgs[g].bg_free_blocks_count, free_blks);
            }
            total_free_blocks += free_blks;

            uint32_t g_ino_start = g * c.sb.s_inodes_per_group + 1u;
            uint32_t g_ino_end = g_ino_start + c.sb.s_inodes_per_group;
            if (g_ino_end > c.sb.s_inodes_count + 1u)
                g_ino_end = c.sb.s_inodes_count + 1u;

            uint32_t free_inos = 0;
            uint32_t used_dirs = 0;
            for (uint32_t ino = g_ino_start; ino < g_ino_end; ino++) {
                if (inode_bitmap_get(&c, ino) == 0)
                    free_inos++;
                if (c.inode_reachable[ino]) {
                    const ext2_inode_t *in = get_inode(&c, ino);
                    if (in && (in->i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR)
                        used_dirs++;
                }
            }
            if (free_inos != c.bgs[g].bg_free_inodes_count) {
                chk_err(&c, 2, "T2-COUNTERS: group %u bg_free_inodes=%u != actual=%u",
                        g, c.bgs[g].bg_free_inodes_count, free_inos);
            }
            if (used_dirs != c.bgs[g].bg_used_dirs_count) {
                chk_err(&c, 2, "T2-COUNTERS: group %u bg_used_dirs=%u != actual=%u",
                        g, c.bgs[g].bg_used_dirs_count, used_dirs);
            }
            total_free_inodes += free_inos;
        }

        if (total_free_blocks != c.sb.s_free_blocks_count) {
            chk_err(&c, 2, "T2-COUNTERS: sb s_free_blocks=%u != sum=%u",
                    c.sb.s_free_blocks_count, total_free_blocks);
        }
        if (total_free_inodes != c.sb.s_free_inodes_count) {
            chk_err(&c, 2, "T2-COUNTERS: sb s_free_inodes=%u != sum=%u",
                    c.sb.s_free_inodes_count, total_free_inodes);
        }
    }

cleanup:
    free(c.is_meta_block);
    free(c.block_owner);
    free(c.inode_reachable);
    free(c.dir_visited);
    free(c.in_ancestor);
    free(c.actual_refs);
    free(c.dir_dotdot);
    free(c.dir_parent_cnt);
    free(c.dir_first_parent);
    free(c.edge_parent);
    free(c.edge_child);

    rep->ok = (rep->tier1_errors == 0 && (mode == EXT2_CHK_CRASH || rep->tier2_errors == 0)) ? 1 : 0;
    return rep->ok ? 0 : -1;
}

/* ── Production VFS remount-and-walk verifier ──────────────────── */

typedef struct {
    uint8_t *img;
    size_t   img_bytes;
    uint64_t sector_count;
} remount_ram_t;

static int remount_ram_read(block_device_t *dev, uint64_t lba, uint32_t count, void *buf)
{
    remount_ram_t *r = (remount_ram_t *)dev->private_data;
    if (!r || lba > r->sector_count || count > r->sector_count - lba)
        return -EIO;
    memcpy(buf, r->img + lba * 512u, (size_t)count * 512u);
    return 0;
}

static int remount_ram_write(block_device_t *dev, uint64_t lba, uint32_t count, const void *buf)
{
    remount_ram_t *r = (remount_ram_t *)dev->private_data;
    if (!r || lba > r->sector_count || count > r->sector_count - lba)
        return -EIO;
    memcpy(r->img + lba * 512u, buf, (size_t)count * 512u);
    return 0;
}

static int remount_ram_flush(block_device_t *dev)
{
    (void)dev;
    return 0;
}

static const struct block_device_ops s_remount_ops = {
    .read  = remount_ram_read,
    .write = remount_ram_write,
    .flush = remount_ram_flush,
};

static int walk_mounted_dir(const char *path,
                            int depth,
                            uint32_t *files_read,
                            uint32_t *dirs_walked,
                            char *err_buf,
                            size_t err_buf_sz)
{
    if (depth > 32) {
        if (err_buf && err_buf_sz)
            snprintf(err_buf, err_buf_sz, "T1-REMOUNT: depth > 32 at %s", path);
        return -ELOOP;
    }

    vfs_node_t *dir = vfs_lookup(path);
    if (!dir) {
        if (err_buf && err_buf_sz)
            snprintf(err_buf, err_buf_sz, "T1-REMOUNT: vfs_lookup(%s) failed", path);
        return -ENOENT;
    }
    (*dirs_walked)++;

    uint32_t idx = 0;
    char name_buf[VFS_NAME_MAX];
    vfs_dirent_t dent;
    uint8_t io_buf[4096];
    int rc = 0;

    while (idx < 512u) {
        memset(&dent, 0, sizeof(dent));
        dent.name = name_buf;
        name_buf[0] = '\0';
        if (vfs_readdir(dir, idx, &dent) != 0 || dent.name[0] == '\0')
            break;
        idx++;

        if (strcmp(dent.name, ".") == 0 || strcmp(dent.name, "..") == 0)
            continue;

        char child_path[512];
        if (strcmp(path, "/") == 0)
            snprintf(child_path, sizeof(child_path), "/%s", dent.name);
        else
            snprintf(child_path, sizeof(child_path), "%s/%s", path, dent.name);

        if (dent.type == VFS_DIR) {
            rc = walk_mounted_dir(child_path, depth + 1, files_read, dirs_walked,
                                  err_buf, err_buf_sz);
            if (rc != 0)
                break;
        } else if (dent.type == VFS_SYMLINK) {
            vfs_node_t *ln = NULL;
            int lrc = vfs_lookup_at(AT_FDCWD, child_path, LOOKUP_NOFOLLOW, &ln);
            if (lrc != 0 || !ln) {
                if (err_buf && err_buf_sz)
                    snprintf(err_buf, err_buf_sz, "T1-REMOUNT: lookup_at(%s) rc=%d", child_path, lrc);
                rc = lrc != 0 ? lrc : -ENOENT;
                break;
            }
            char target[256];
            int rlen = (ln->i_ops && ln->i_ops->readlink)
                           ? ln->i_ops->readlink(ln, target, sizeof(target) - 1u)
                           : -ENOSYS;
            vfs_node_put(ln);
            if (rlen < 0) {
                if (err_buf && err_buf_sz)
                    snprintf(err_buf, err_buf_sz, "T1-REMOUNT: readlink(%s) rc=%d", child_path, rlen);
                rc = rlen;
                break;
            }
            (*files_read)++;
        } else {
            vfs_node_t *fn = vfs_lookup(child_path);
            if (!fn) {
                if (err_buf && err_buf_sz)
                    snprintf(err_buf, err_buf_sz, "T1-REMOUNT: lookup(%s) failed", child_path);
                rc = -ENOENT;
                break;
            }
            uint64_t off = 0;
            while (off < fn->size) {
                size_t chunk = (fn->size - off > sizeof(io_buf)) ? sizeof(io_buf) : (size_t)(fn->size - off);
                int got = vfs_read(fn, off, chunk, io_buf);
                if (got < 0 || (size_t)got != chunk) {
                    if (err_buf && err_buf_sz)
                        snprintf(err_buf, err_buf_sz, "T1-REMOUNT: read(%s, off=%llu) got=%d",
                                 child_path, (unsigned long long)off, got);
                    rc = -EIO;
                    break;
                }
                off += (uint64_t)got;
            }
            vfs_node_put(fn);
            if (rc != 0)
                break;
            (*files_read)++;
        }
    }

    vfs_node_put(dir);
    return rc;
}

int ext2_check_remount_and_walk(const uint8_t *img,
                                size_t img_bytes,
                                uint32_t *out_files_read,
                                uint32_t *out_dirs_walked,
                                char *err_buf,
                                size_t err_buf_sz)
{
    if (err_buf && err_buf_sz)
        err_buf[0] = '\0';
    if (!img || img_bytes < 4096u || (img_bytes % 512u) != 0)
        return -EINVAL;

    remount_ram_t ram;
    ram.img = (uint8_t *)malloc(img_bytes);
    if (!ram.img)
        return -ENOMEM;
    memcpy(ram.img, img, img_bytes);
    ram.img_bytes = img_bytes;
    ram.sector_count = img_bytes / 512u;

    bcache_reset_for_test();
    block_device_reset_for_test();
    vfs_init();

    struct block_device_desc desc;
    memset(&desc, 0, sizeof(desc));
    desc.name = "crash_remount0";
    desc.sector_count = ram.sector_count;
    desc.sector_size = 512u;
    desc.ops = &s_remount_ops;
    desc.private_data = &ram;
    desc.kind = BLOCK_DISK;

    block_device_t *dev = NULL;
    int rc = block_device_register(&desc, &dev);
    if (rc != 0 || !dev) {
        if (err_buf && err_buf_sz)
            snprintf(err_buf, err_buf_sz, "T1-REMOUNT: block_device_register rc=%d", rc);
        free(ram.img);
        return rc != 0 ? rc : -EIO;
    }

    rc = vfs_mount_fs("ext2", "/", dev, NULL);
    if (rc != 0) {
        if (err_buf && err_buf_sz)
            snprintf(err_buf, err_buf_sz, "T1-REMOUNT: vfs_mount_fs rc=%d", rc);
        free(ram.img);
        return rc;
    }

    uint32_t files_read = 0, dirs_walked = 0;
    rc = walk_mounted_dir("/", 0, &files_read, &dirs_walked, err_buf, err_buf_sz);

    vfs_init();
    bcache_reset_for_test();
    block_device_reset_for_test();
    free(ram.img);

    if (out_files_read)
        *out_files_read = files_read;
    if (out_dirs_walked)
        *out_dirs_walked = dirs_walked;
    return rc;
}
