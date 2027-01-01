#include "fat32_fmt.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define FAT32_SECTOR_SIZE      512u
#define FAT32_RESERVED_SECTORS 32u
#define FAT32_NUM_FATS         2u
#define FAT32_ROOT_CLUSTER     2u
#define FAT32_FSINFO_SECTOR    1u
#define FAT32_BACKUP_BOOT      6u
#define FAT32_BACKUP_FSINFO    7u
#define FAT32_MIN_CLUSTERS     65525ULL
#define FAT32_MAX_CLUSTERS     0x0FFFFFF4ULL
#define FAT32_ZERO_CHUNK       (64u * 1024u)

static void format_fat_label(char out[11], const char *in)
{
    memset(out, ' ', 11);
    if (!in || in[0] == '\0')
        in = "OS01_ESP";
    size_t j = 0;
    for (size_t i = 0; in[i] != '\0' && j < 11; i++) {
        unsigned char c = (unsigned char)in[i];
        if (c >= 'a' && c <= 'z')
            c = (unsigned char)(c - 'a' + 'A');
        if (c < 0x20 || c > 0x7E)
            continue;
        out[j++] = (char)c;
    }
    if (j == 0)
        memcpy(out, "NO NAME    ", 11);
}

static uint32_t choose_spc(uint64_t total_sectors)
{
    const uint64_t sectors_260m = 260ULL * 2048ULL;
    const uint64_t sectors_8g   = 8ULL   * 1024ULL * 2048ULL;
    const uint64_t sectors_16g  = 16ULL  * 1024ULL * 2048ULL;
    const uint64_t sectors_32g  = 32ULL  * 1024ULL * 2048ULL;

    if (total_sectors < sectors_260m) return 1u;
    if (total_sectors < sectors_8g)   return 8u;
    if (total_sectors < sectors_16g)  return 16u;
    if (total_sectors < sectors_32g)  return 32u;
    return 64u;
}

static int zero_sectors(const diskfmt_io_t *io, uint64_t start_lba, uint64_t count,
                        uint8_t *zero_buf, size_t zero_buf_bytes)
{
    uint64_t max_sec = zero_buf_bytes / FAT32_SECTOR_SIZE;
    while (count > 0) {
        uint64_t n = (count > max_sec) ? max_sec : count;
        int rc = io->write_at(io->ctx, start_lba * FAT32_SECTOR_SIZE,
                              zero_buf, (size_t)(n * FAT32_SECTOR_SIZE));
        if (rc < 0)
            return rc;
        start_lba += n;
        count -= n;
    }
    return 0;
}

int fat32_fmt_format(const diskfmt_io_t *io,
                     const fat32_fmt_opts_t *opts,
                     fat32_fmt_result_t *out)
{
    if (!io || !io->write_at)
        return -EINVAL;
    if (io->sector_size != FAT32_SECTOR_SIZE)
        return -EINVAL;

    uint64_t total_sectors = io->total_bytes / FAT32_SECTOR_SIZE;
    if (total_sectors <= FAT32_RESERVED_SECTORS + 64ULL || total_sectors > 0xFFFFFFFFULL)
        return -EINVAL;

    uint32_t spc = choose_spc(total_sectors);
    uint64_t tmp1 = total_sectors - FAT32_RESERVED_SECTORS;
    uint64_t tmp2 = 256ULL * spc + FAT32_NUM_FATS;
    uint32_t fat_sz = (uint32_t)((tmp1 + tmp2 - 1ULL) / tmp2);
    if (fat_sz == 0)
        return -EINVAL;

    uint64_t data_sectors = 0;
    uint64_t cluster_count = 0;
    for (;;) {
        if ((uint64_t)FAT32_RESERVED_SECTORS + (uint64_t)FAT32_NUM_FATS * fat_sz >= total_sectors)
            return -ENOSPC;
        data_sectors = total_sectors - FAT32_RESERVED_SECTORS - (uint64_t)FAT32_NUM_FATS * fat_sz;
        cluster_count = data_sectors / spc;
        if ((uint64_t)fat_sz * 128ULL >= cluster_count + 2ULL)
            break;
        fat_sz++;
    }

    if (cluster_count < FAT32_MIN_CLUSTERS || cluster_count > FAT32_MAX_CLUSTERS)
        return -ENOSPC;

    uint32_t vol_id = 0x4F533031u; /* fallback if no get_random */
    if (io->get_random) {
        int rc = io->get_random(io->ctx, &vol_id, sizeof(vol_id));
        if (rc < 0)
            return rc;
        if (vol_id == 0)
            vol_id = 0x4F533031u;
    }

    char label[11];
    format_fat_label(label, opts ? opts->label : NULL);

    /* Sector 0: Boot Sector / BPB */
    uint8_t bpb[FAT32_SECTOR_SIZE];
    memset(bpb, 0, sizeof(bpb));
    bpb[0] = 0xEB;
    bpb[1] = 0x58;
    bpb[2] = 0x90;
    memcpy(bpb + 3, "OS01FMT ", 8);
    diskfmt_put_le16(bpb + 11, FAT32_SECTOR_SIZE);
    bpb[13] = (uint8_t)spc;
    diskfmt_put_le16(bpb + 14, FAT32_RESERVED_SECTORS);
    bpb[16] = FAT32_NUM_FATS;
    diskfmt_put_le16(bpb + 17, 0u);                  /* root_entries = 0 */
    diskfmt_put_le16(bpb + 19, 0u);                  /* total_sectors_16 = 0 */
    bpb[21] = 0xF8;                                  /* media */
    diskfmt_put_le16(bpb + 22, 0u);                  /* sectors_per_fat_16 = 0 */
    diskfmt_put_le16(bpb + 24, 63u);                 /* sectors_per_track */
    diskfmt_put_le16(bpb + 26, 255u);                /* num_heads */
    diskfmt_put_le32(bpb + 28, 0u);                  /* hidden_sectors */
    diskfmt_put_le32(bpb + 32, (uint32_t)total_sectors);
    diskfmt_put_le32(bpb + 36, fat_sz);              /* sectors_per_fat_32 */
    diskfmt_put_le16(bpb + 40, 0u);                  /* ext_flags */
    diskfmt_put_le16(bpb + 42, 0u);                  /* fs_version */
    diskfmt_put_le32(bpb + 44, FAT32_ROOT_CLUSTER);  /* root_cluster = 2 */
    diskfmt_put_le16(bpb + 48, FAT32_FSINFO_SECTOR); /* fs_info = 1 */
    diskfmt_put_le16(bpb + 50, FAT32_BACKUP_BOOT);   /* backup_boot = 6 */
    bpb[64] = 0x80;                                  /* drive_num */
    bpb[65] = 0x00;
    bpb[66] = 0x29;                                  /* boot_sig */
    diskfmt_put_le32(bpb + 67, vol_id);
    memcpy(bpb + 71, label, 11);
    memcpy(bpb + 82, "FAT32   ", 8);
    bpb[510] = 0x55;
    bpb[511] = 0xAA;

    /* Sector 1: FSInfo */
    uint8_t fsinfo[FAT32_SECTOR_SIZE];
    memset(fsinfo, 0, sizeof(fsinfo));
    diskfmt_put_le32(fsinfo + 0,   0x41615252u); /* FSI_LeadSig */
    diskfmt_put_le32(fsinfo + 484, 0x61417272u); /* FSI_StrucSig */
    diskfmt_put_le32(fsinfo + 488, (uint32_t)(cluster_count - 1ULL)); /* FSI_Free_Count */
    diskfmt_put_le32(fsinfo + 492, 3u);          /* FSI_Nxt_Free */
    diskfmt_put_le32(fsinfo + 508, 0xAA550000u); /* FSI_TrailSig */

    uint8_t *zero_buf = (uint8_t *)calloc(1, FAT32_ZERO_CHUNK);
    if (!zero_buf)
        return -ENOMEM;

    int rc = 0;

    /* Zero all reserved sectors first, then write primary & backup boot + fsinfo */
    rc = zero_sectors(io, 0, FAT32_RESERVED_SECTORS, zero_buf, FAT32_ZERO_CHUNK);
    if (rc < 0) goto done;

    rc = io->write_at(io->ctx, 0ULL, bpb, FAT32_SECTOR_SIZE);
    if (rc < 0) goto done;
    rc = io->write_at(io->ctx, (uint64_t)FAT32_FSINFO_SECTOR * FAT32_SECTOR_SIZE,
                      fsinfo, FAT32_SECTOR_SIZE);
    if (rc < 0) goto done;
    rc = io->write_at(io->ctx, (uint64_t)FAT32_BACKUP_BOOT * FAT32_SECTOR_SIZE,
                      bpb, FAT32_SECTOR_SIZE);
    if (rc < 0) goto done;
    rc = io->write_at(io->ctx, (uint64_t)FAT32_BACKUP_FSINFO * FAT32_SECTOR_SIZE,
                      fsinfo, FAT32_SECTOR_SIZE);
    if (rc < 0) goto done;

    /* FAT1 and FAT2 */
    uint8_t fat_sec0[FAT32_SECTOR_SIZE];
    memset(fat_sec0, 0, sizeof(fat_sec0));
    diskfmt_put_le32(fat_sec0 + 0, 0x0FFFFFF8u); /* Media descriptor */
    diskfmt_put_le32(fat_sec0 + 4, 0x0FFFFFFFu); /* Clean EOC */
    diskfmt_put_le32(fat_sec0 + 8, 0x0FFFFFFFu); /* Root cluster 2 EOC */

    for (uint32_t f = 0; f < FAT32_NUM_FATS; f++) {
        uint64_t fat_lba = (uint64_t)FAT32_RESERVED_SECTORS + (uint64_t)f * fat_sz;
        rc = io->write_at(io->ctx, fat_lba * FAT32_SECTOR_SIZE, fat_sec0, FAT32_SECTOR_SIZE);
        if (rc < 0) goto done;
        if (fat_sz > 1u) {
            rc = zero_sectors(io, fat_lba + 1ULL, fat_sz - 1ULL, zero_buf, FAT32_ZERO_CHUNK);
            if (rc < 0) goto done;
        }
    }

    /* Root directory cluster (cluster 2) */
    uint64_t root_lba = (uint64_t)FAT32_RESERVED_SECTORS + (uint64_t)FAT32_NUM_FATS * fat_sz;
    rc = zero_sectors(io, root_lba, spc, zero_buf, FAT32_ZERO_CHUNK);
    if (rc < 0) goto done;

    if (memcmp(label, "NO NAME    ", 11) != 0) {
        uint8_t root_sec0[FAT32_SECTOR_SIZE];
        memset(root_sec0, 0, sizeof(root_sec0));
        memcpy(root_sec0 + 0, label, 11);
        root_sec0[11] = 0x08; /* FAT_ATTR_VOLUME_ID */
        rc = io->write_at(io->ctx, root_lba * FAT32_SECTOR_SIZE, root_sec0, FAT32_SECTOR_SIZE);
        if (rc < 0) goto done;
    }

    if (out) {
        out->total_sectors       = (uint32_t)total_sectors;
        out->sectors_per_cluster = spc;
        out->fat_sectors         = fat_sz;
        out->cluster_count       = (uint32_t)cluster_count;
        out->volume_id           = vol_id;
    }

done:
    free(zero_buf);
    return rc;
}
