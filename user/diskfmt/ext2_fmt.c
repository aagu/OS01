#include "ext2_fmt.h"

#include <errno.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

#define EXT2_BLOCK_SIZE         4096u
#define EXT2_LOG_BLOCK_SIZE     2u
#define EXT2_INODE_SIZE         128u
#define EXT2_INODES_PER_BLOCK   (EXT2_BLOCK_SIZE / EXT2_INODE_SIZE) /* 32 */
#define EXT2_BLOCKS_PER_GROUP   32768u
#define EXT2_MIN_BLOCKS         2048u /* 8 MiB */
#define EXT2_MAGIC              0xEF53u
#define EXT2_DYNAMIC_REV        1u
#define EXT2_FIRST_INO          11u
#define EXT2_ROOT_INO           2u
#define EXT2_LNF_INO            11u
#define EXT2_VALID_FS           1u
#define EXT2_ERRORS_CONTINUE    1u
#define EXT2_FEAT_INCOMPAT_FT   0x0002u
#define EXT2_FEAT_RO_SPARSE     0x0001u
#define EXT2_FT_DIR             2u
#define EXT2_DESC_SIZE          32u
#define EXT2_ZERO_BLOCKS_CHUNK  16u /* 64 KiB */

static bool is_power_of(uint32_t v, uint32_t base)
{
    if (v == 0) return false;
    while (v > 1u) {
        if ((v % base) != 0)
            return false;
        v /= base;
    }
    return true;
}

static bool group_has_super(uint32_t g)
{
    return g == 0u || g == 1u ||
           is_power_of(g, 3u) || is_power_of(g, 5u) || is_power_of(g, 7u);
}

static void bitmap_set_range(uint8_t *bm, uint32_t start_bit, uint32_t end_bit)
{
    for (uint32_t b = start_bit; b < end_bit; b++)
        bm[b >> 3] |= (uint8_t)(1u << (b & 7u));
}

static void write_dir_entry(uint8_t *buf, uint32_t off, uint32_t ino,
                            uint16_t rec_len, uint8_t file_type, const char *name)
{
    uint8_t nlen = (uint8_t)strlen(name);
    diskfmt_put_le32(buf + off + 0, ino);
    diskfmt_put_le16(buf + off + 4, rec_len);
    buf[off + 6] = nlen;
    buf[off + 7] = file_type;
    memcpy(buf + off + 8, name, nlen);
}

static void write_inode(uint8_t *buf, uint32_t off, uint16_t mode,
                        uint32_t size, uint32_t now, uint16_t links,
                        uint32_t blocks_512, uint32_t data_blk)
{
    uint8_t *p = buf + off;
    memset(p, 0, EXT2_INODE_SIZE);
    diskfmt_put_le16(p + 0,  mode);
    diskfmt_put_le16(p + 2,  0u);          /* uid */
    diskfmt_put_le32(p + 4,  size);
    diskfmt_put_le32(p + 8,  now);         /* atime */
    diskfmt_put_le32(p + 12, now);         /* ctime */
    diskfmt_put_le32(p + 16, now);         /* mtime */
    diskfmt_put_le32(p + 20, 0u);          /* dtime */
    diskfmt_put_le16(p + 24, 0u);          /* gid */
    diskfmt_put_le16(p + 26, links);
    diskfmt_put_le32(p + 28, blocks_512);
    diskfmt_put_le32(p + 40, data_blk);    /* i_block[0] */
}

static void build_superblock(uint8_t sb[1024],
                             uint32_t total_inodes,
                             uint32_t total_blocks,
                             uint32_t r_blocks,
                             uint32_t free_blocks,
                             uint32_t free_inodes,
                             uint32_t inodes_per_group,
                             uint32_t now,
                             uint16_t block_group_nr,
                             const uint8_t uuid[16],
                             const char *label)
{
    memset(sb, 0, 1024);
    diskfmt_put_le32(sb + 0,  total_inodes);
    diskfmt_put_le32(sb + 4,  total_blocks);
    diskfmt_put_le32(sb + 8,  r_blocks);
    diskfmt_put_le32(sb + 12, free_blocks);
    diskfmt_put_le32(sb + 16, free_inodes);
    diskfmt_put_le32(sb + 20, 0u); /* s_first_data_block = 0 for 4 KiB */
    diskfmt_put_le32(sb + 24, EXT2_LOG_BLOCK_SIZE);
    diskfmt_put_le32(sb + 28, EXT2_LOG_BLOCK_SIZE);
    diskfmt_put_le32(sb + 32, EXT2_BLOCKS_PER_GROUP);
    diskfmt_put_le32(sb + 36, EXT2_BLOCKS_PER_GROUP);
    diskfmt_put_le32(sb + 40, inodes_per_group);
    diskfmt_put_le32(sb + 44, 0u); /* s_mtime */
    diskfmt_put_le32(sb + 48, now); /* s_wtime */
    diskfmt_put_le16(sb + 52, 0u); /* s_mnt_count */
    diskfmt_put_le16(sb + 54, 0xFFFFu); /* s_max_mnt_count */
    diskfmt_put_le16(sb + 56, EXT2_MAGIC);
    diskfmt_put_le16(sb + 58, EXT2_VALID_FS);
    diskfmt_put_le16(sb + 60, EXT2_ERRORS_CONTINUE);
    diskfmt_put_le16(sb + 62, 0u);
    diskfmt_put_le32(sb + 64, now); /* s_lastcheck */
    diskfmt_put_le32(sb + 68, 0u);  /* s_checkinterval */
    diskfmt_put_le32(sb + 72, 0u);  /* s_creator_os = Linux */
    diskfmt_put_le32(sb + 76, EXT2_DYNAMIC_REV);
    diskfmt_put_le16(sb + 80, 0u);
    diskfmt_put_le16(sb + 82, 0u);
    diskfmt_put_le32(sb + 84, EXT2_FIRST_INO);
    diskfmt_put_le16(sb + 88, EXT2_INODE_SIZE);
    diskfmt_put_le16(sb + 90, block_group_nr);
    diskfmt_put_le32(sb + 92, 0u); /* s_feature_compat */
    diskfmt_put_le32(sb + 96, EXT2_FEAT_INCOMPAT_FT);
    diskfmt_put_le32(sb + 100, EXT2_FEAT_RO_SPARSE);
    memcpy(sb + 104, uuid, 16);
    if (label && label[0] != '\0') {
        size_t n = strlen(label);
        if (n > 16) n = 16;
        memcpy(sb + 120, label, n);
    }
}

static int zero_blocks(const diskfmt_io_t *io, uint32_t start_blk, uint32_t count,
                       uint8_t *zero_buf, uint32_t zero_buf_blocks)
{
    while (count > 0) {
        uint32_t n = (count > zero_buf_blocks) ? zero_buf_blocks : count;
        int rc = io->write_at(io->ctx, (uint64_t)start_blk * EXT2_BLOCK_SIZE,
                              zero_buf, (size_t)n * EXT2_BLOCK_SIZE);
        if (rc < 0)
            return rc;
        start_blk += n;
        count -= n;
    }
    return 0;
}

typedef struct grp_layout {
    uint32_t base_blk;
    uint32_t blocks;
    uint32_t block_bitmap;
    uint32_t inode_bitmap;
    uint32_t inode_table;
    uint32_t used_blocks;
    uint16_t free_blocks;
    uint16_t free_inodes;
    uint16_t used_dirs;
} grp_layout_t;

int ext2_fmt_format(const diskfmt_io_t *io,
                    const ext2_fmt_opts_t *opts,
                    ext2_fmt_result_t *out)
{
    if (!io || !io->write_at)
        return -EINVAL;
    if (io->sector_size != 512u)
        return -EINVAL;

    uint64_t total_blocks_64 = io->total_bytes / EXT2_BLOCK_SIZE;
    if (total_blocks_64 < EXT2_MIN_BLOCKS || total_blocks_64 > 0xFFFFFFFFULL)
        return -ENOSPC;

    uint32_t total_blocks = (uint32_t)total_blocks_64;
    uint32_t num_groups = (uint32_t)((total_blocks_64 + EXT2_BLOCKS_PER_GROUP - 1ULL) /
                                     EXT2_BLOCKS_PER_GROUP);

    /* Choose inodes_per_group (~1 inode per 16 KiB = 4 blocks) */
    uint64_t target_inodes = total_blocks_64 / 4ULL;
    uint32_t ipg = (uint32_t)(target_inodes / num_groups);
    ipg = (ipg / EXT2_INODES_PER_BLOCK) * EXT2_INODES_PER_BLOCK;
    if (ipg < 1024u) ipg = 1024u;
    if (ipg > EXT2_BLOCKS_PER_GROUP) ipg = EXT2_BLOCKS_PER_GROUP;

    uint32_t gdt_blocks = (num_groups * EXT2_DESC_SIZE + EXT2_BLOCK_SIZE - 1u) / EXT2_BLOCK_SIZE;
    uint32_t itable_blocks = (ipg * EXT2_INODE_SIZE) / EXT2_BLOCK_SIZE;

    /* Ensure group 0 fits metadata + root + lost+found + data headroom */
    while (ipg > 128u && (1u + gdt_blocks + 2u + itable_blocks + 32u) > total_blocks) {
        ipg -= EXT2_INODES_PER_BLOCK;
        itable_blocks = (ipg * EXT2_INODE_SIZE) / EXT2_BLOCK_SIZE;
    }

    /* Trim undersized tail group (same policy as mke2fs) */
    while (num_groups > 1u) {
        uint32_t last_g = num_groups - 1u;
        uint32_t last_blocks = total_blocks - last_g * EXT2_BLOCKS_PER_GROUP;
        uint32_t last_meta = (group_has_super(last_g) ? (1u + gdt_blocks) : 0u) +
                             2u + itable_blocks;
        if (last_blocks >= last_meta + 16u)
            break;
        total_blocks = last_g * EXT2_BLOCKS_PER_GROUP;
        num_groups--;
        gdt_blocks = (num_groups * EXT2_DESC_SIZE + EXT2_BLOCK_SIZE - 1u) / EXT2_BLOCK_SIZE;
    }

    grp_layout_t *groups = (grp_layout_t *)calloc(num_groups, sizeof(grp_layout_t));
    uint8_t *gdt_buf     = (uint8_t *)calloc(gdt_blocks, EXT2_BLOCK_SIZE);
    uint8_t *blk_buf     = (uint8_t *)calloc(1, EXT2_BLOCK_SIZE);
    uint8_t *zero_buf    = (uint8_t *)calloc(EXT2_ZERO_BLOCKS_CHUNK, EXT2_BLOCK_SIZE);
    if (!groups || !gdt_buf || !blk_buf || !zero_buf) {
        free(groups); free(gdt_buf); free(blk_buf); free(zero_buf);
        return -ENOMEM;
    }

    int rc = 0;
    uint32_t root_data_blk = 0;
    uint32_t lnf_data_blk  = 0;
    uint32_t total_free_blocks = 0;
    uint32_t total_free_inodes = 0;

    for (uint32_t g = 0; g < num_groups; g++) {
        grp_layout_t *gl = &groups[g];
        gl->base_blk = g * EXT2_BLOCKS_PER_GROUP;
        gl->blocks   = (g == num_groups - 1u)
                       ? (total_blocks - gl->base_blk)
                       : EXT2_BLOCKS_PER_GROUP;

        uint32_t cur = gl->base_blk;
        if (group_has_super(g))
            cur += 1u + gdt_blocks;

        gl->block_bitmap = cur++;
        gl->inode_bitmap = cur++;
        gl->inode_table  = cur;
        cur += itable_blocks;

        if (g == 0u) {
            root_data_blk = cur++;
            lnf_data_blk  = cur++;
        }

        gl->used_blocks = cur - gl->base_blk;
        if (gl->used_blocks >= gl->blocks) {
            rc = -ENOSPC;
            goto done;
        }
        gl->free_blocks = (uint16_t)(gl->blocks - gl->used_blocks);
        gl->free_inodes = (g == 0u) ? (uint16_t)(ipg - EXT2_FIRST_INO) : (uint16_t)ipg;
        gl->used_dirs   = (g == 0u) ? 2u : 0u;

        total_free_blocks += gl->free_blocks;
        total_free_inodes += gl->free_inodes;

        uint8_t *gd = gdt_buf + (size_t)g * EXT2_DESC_SIZE;
        diskfmt_put_le32(gd + 0,  gl->block_bitmap);
        diskfmt_put_le32(gd + 4,  gl->inode_bitmap);
        diskfmt_put_le32(gd + 8,  gl->inode_table);
        diskfmt_put_le16(gd + 12, gl->free_blocks);
        diskfmt_put_le16(gd + 14, gl->free_inodes);
        diskfmt_put_le16(gd + 16, gl->used_dirs);
    }

    uint8_t uuid[16];
    if (io->get_random) {
        rc = io->get_random(io->ctx, uuid, sizeof(uuid));
        if (rc < 0) goto done;
    } else {
        for (size_t i = 0; i < 16; i++) uuid[i] = (uint8_t)(0xA0u + i);
    }
    uuid[6] = (uint8_t)((uuid[6] & 0x0Fu) | 0x40u);
    uuid[8] = (uint8_t)((uuid[8] & 0x3Fu) | 0x80u);

    uint32_t total_inodes = num_groups * ipg;
    uint32_t r_blocks = total_blocks / 20u;
    uint32_t now = (opts && opts->now_epoch != 0u) ? opts->now_epoch : 1767225600u;
    const char *label = (opts && opts->label) ? opts->label : "OS01_ROOT";

    /* Write each group's metadata */
    for (uint32_t g = 0; g < num_groups; g++) {
        const grp_layout_t *gl = &groups[g];

        if (group_has_super(g)) {
            memset(blk_buf, 0, EXT2_BLOCK_SIZE);
            uint32_t sb_off = (g == 0u) ? 1024u : 0u;
            build_superblock(blk_buf + sb_off, total_inodes, total_blocks, r_blocks,
                             total_free_blocks, total_free_inodes, ipg, now,
                             (uint16_t)g, uuid, label);
            rc = io->write_at(io->ctx, (uint64_t)gl->base_blk * EXT2_BLOCK_SIZE,
                              blk_buf, EXT2_BLOCK_SIZE);
            if (rc < 0) goto done;

            rc = io->write_at(io->ctx, (uint64_t)(gl->base_blk + 1u) * EXT2_BLOCK_SIZE,
                              gdt_buf, (size_t)gdt_blocks * EXT2_BLOCK_SIZE);
            if (rc < 0) goto done;
        }

        /* Block bitmap */
        memset(blk_buf, 0, EXT2_BLOCK_SIZE);
        bitmap_set_range(blk_buf, 0u, gl->used_blocks);
        if (gl->blocks < EXT2_BLOCKS_PER_GROUP)
            bitmap_set_range(blk_buf, gl->blocks, EXT2_BLOCKS_PER_GROUP);
        rc = io->write_at(io->ctx, (uint64_t)gl->block_bitmap * EXT2_BLOCK_SIZE,
                          blk_buf, EXT2_BLOCK_SIZE);
        if (rc < 0) goto done;

        /* Inode bitmap */
        memset(blk_buf, 0, EXT2_BLOCK_SIZE);
        if (g == 0u)
            bitmap_set_range(blk_buf, 0u, EXT2_FIRST_INO);
        if (ipg < EXT2_BLOCK_SIZE * 8u)
            bitmap_set_range(blk_buf, ipg, EXT2_BLOCK_SIZE * 8u);
        rc = io->write_at(io->ctx, (uint64_t)gl->inode_bitmap * EXT2_BLOCK_SIZE,
                          blk_buf, EXT2_BLOCK_SIZE);
        if (rc < 0) goto done;

        /* Zero inode table */
        rc = zero_blocks(io, gl->inode_table, itable_blocks,
                         zero_buf, EXT2_ZERO_BLOCKS_CHUNK);
        if (rc < 0) goto done;

        /* Populate inode 2 (/) and inode 11 (lost+found) in group 0 */
        if (g == 0u) {
            memset(blk_buf, 0, EXT2_BLOCK_SIZE);
            write_inode(blk_buf, (EXT2_ROOT_INO - 1u) * EXT2_INODE_SIZE,
                        0040755u, EXT2_BLOCK_SIZE, now, 3u, 8u, root_data_blk);
            write_inode(blk_buf, (EXT2_LNF_INO - 1u) * EXT2_INODE_SIZE,
                        0040700u, EXT2_BLOCK_SIZE, now, 2u, 8u, lnf_data_blk);
            rc = io->write_at(io->ctx, (uint64_t)gl->inode_table * EXT2_BLOCK_SIZE,
                              blk_buf, EXT2_BLOCK_SIZE);
            if (rc < 0) goto done;
        }
    }

    /* Root directory data block */
    memset(blk_buf, 0, EXT2_BLOCK_SIZE);
    write_dir_entry(blk_buf, 0u,  EXT2_ROOT_INO, 12u,                   EXT2_FT_DIR, ".");
    write_dir_entry(blk_buf, 12u, EXT2_ROOT_INO, 12u,                   EXT2_FT_DIR, "..");
    write_dir_entry(blk_buf, 24u, EXT2_LNF_INO,  EXT2_BLOCK_SIZE - 24u, EXT2_FT_DIR, "lost+found");
    rc = io->write_at(io->ctx, (uint64_t)root_data_blk * EXT2_BLOCK_SIZE,
                      blk_buf, EXT2_BLOCK_SIZE);
    if (rc < 0) goto done;

    /* lost+found directory data block */
    memset(blk_buf, 0, EXT2_BLOCK_SIZE);
    write_dir_entry(blk_buf, 0u,  EXT2_LNF_INO,  12u,                   EXT2_FT_DIR, ".");
    write_dir_entry(blk_buf, 12u, EXT2_ROOT_INO, EXT2_BLOCK_SIZE - 12u, EXT2_FT_DIR, "..");
    rc = io->write_at(io->ctx, (uint64_t)lnf_data_blk * EXT2_BLOCK_SIZE,
                      blk_buf, EXT2_BLOCK_SIZE);
    if (rc < 0) goto done;

    if (out) {
        out->block_size       = EXT2_BLOCK_SIZE;
        out->total_blocks     = total_blocks;
        out->num_groups       = num_groups;
        out->blocks_per_group = EXT2_BLOCKS_PER_GROUP;
        out->inodes_per_group = ipg;
        out->total_inodes     = total_inodes;
        out->free_blocks      = total_free_blocks;
        out->free_inodes      = total_free_inodes;
        memcpy(out->uuid, uuid, 16);
    }

done:
    free(groups);
    free(gdt_buf);
    free(blk_buf);
    free(zero_buf);
    return rc;
}
