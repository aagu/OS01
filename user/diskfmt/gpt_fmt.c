#include "gpt_fmt.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#define GPT_SECTOR_SIZE       512u
#define GPT_HEADER_SIZE       92u
#define GPT_NUM_ENTRIES       128u
#define GPT_ENTRY_SIZE        128u
#define GPT_ARRAY_BYTES       (GPT_NUM_ENTRIES * GPT_ENTRY_SIZE)
#define GPT_ARRAY_SECTORS     (GPT_ARRAY_BYTES / GPT_SECTOR_SIZE)
#define GPT_ALIGN_SECTORS     2048ULL /* 1 MiB */
#define GPT_WIPE_BYTES        (64u * 1024u)

/* EFI System Partition GUID: C12A7328-F81F-11D2-BA4B-00A0C93EC93B */
static const uint8_t kGuidEsp[16] = {
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11,
    0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B
};

/* Linux Filesystem Data GUID: 0FC63DAF-8483-4772-8E79-3D69D8477DE4 */
static const uint8_t kGuidLinuxFs[16] = {
    0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
    0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4
};

uint32_t gpt_fmt_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        crc ^= (uint32_t)p[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return ~crc;
}

static uint64_t align_up_u64(uint64_t v, uint64_t align)
{
    return (v + align - 1ULL) / align * align;
}

static int gen_guid_v4(const diskfmt_io_t *io, uint8_t out[16])
{
    if (!io->get_random)
        return -ENOSYS;
    int rc = io->get_random(io->ctx, out, 16);
    if (rc < 0)
        return rc;
    /* GPT stores time_hi_and_version at bytes 6..7 (LE16) and clock_seq_hi at byte 8. */
    out[7] = (uint8_t)((out[7] & 0x0Fu) | 0x40u);
    out[8] = (uint8_t)((out[8] & 0x3Fu) | 0x80u);
    return 0;
}

static void write_utf16le_name(uint8_t dst[72], const char *ascii)
{
    memset(dst, 0, 72);
    for (size_t i = 0; i < 36 && ascii[i] != '\0'; i++) {
        dst[i * 2]     = (uint8_t)ascii[i];
        dst[i * 2 + 1] = 0;
    }
}

static void encode_gpt_header(uint8_t sector[GPT_SECTOR_SIZE],
                              uint64_t my_lba,
                              uint64_t alt_lba,
                              uint64_t first_usable,
                              uint64_t last_usable,
                              const uint8_t disk_guid[16],
                              uint64_t entry_lba,
                              uint32_t entries_crc)
{
    memset(sector, 0, GPT_SECTOR_SIZE);
    memcpy(sector + 0, "EFI PART", 8);
    diskfmt_put_le32(sector + 8,  0x00010000u);
    diskfmt_put_le32(sector + 12, GPT_HEADER_SIZE);
    diskfmt_put_le32(sector + 16, 0u); /* CRC placeholder */
    diskfmt_put_le32(sector + 20, 0u);
    diskfmt_put_le64(sector + 24, my_lba);
    diskfmt_put_le64(sector + 32, alt_lba);
    diskfmt_put_le64(sector + 40, first_usable);
    diskfmt_put_le64(sector + 48, last_usable);
    memcpy(sector + 56, disk_guid, 16);
    diskfmt_put_le64(sector + 72, entry_lba);
    diskfmt_put_le32(sector + 80, GPT_NUM_ENTRIES);
    diskfmt_put_le32(sector + 84, GPT_ENTRY_SIZE);
    diskfmt_put_le32(sector + 88, entries_crc);

    uint32_t hdr_crc = gpt_fmt_crc32(sector, GPT_HEADER_SIZE);
    diskfmt_put_le32(sector + 16, hdr_crc);
}

static int wipe_range(const diskfmt_io_t *io, uint64_t byte_off, uint64_t len)
{
    uint8_t *zeros = (uint8_t *)calloc(1, GPT_WIPE_BYTES);
    if (!zeros)
        return -ENOMEM;

    int rc = 0;
    while (len > 0) {
        size_t chunk = (len > GPT_WIPE_BYTES) ? GPT_WIPE_BYTES : (size_t)len;
        rc = io->write_at(io->ctx, byte_off, zeros, chunk);
        if (rc < 0)
            break;
        byte_off += chunk;
        len -= chunk;
    }
    free(zeros);
    return rc;
}

int gpt_fmt_esp_ext2(const diskfmt_io_t *io,
                     const gpt_esp_ext2_opts_t *opts,
                     gpt_esp_ext2_result_t *out)
{
    if (!io || !io->write_at || !io->get_random)
        return -EINVAL;
    if (io->sector_size != GPT_SECTOR_SIZE)
        return -EINVAL;

    uint64_t total_sectors = io->total_bytes / GPT_SECTOR_SIZE;
    uint64_t total_mb = total_sectors / 2048ULL;
    if (total_mb < GPT_FMT_MIN_DISK_MB)
        return -ENOSPC;

    uint32_t esp_mb = (opts && opts->esp_mb != 0) ? opts->esp_mb : GPT_FMT_DEFAULT_ESP_MB;
    if (esp_mb < GPT_FMT_MIN_ESP_MB)
        return -EINVAL;
    if ((uint64_t)esp_mb + GPT_FMT_MIN_ROOT_MB + 2ULL > total_mb)
        return -ENOSPC;

    uint64_t first_usable = 2ULL + GPT_ARRAY_SECTORS;              /* 34 */
    uint64_t last_usable  = total_sectors - 2ULL - GPT_ARRAY_SECTORS; /* total - 34 */
    uint64_t esp_start    = GPT_ALIGN_SECTORS;                     /* 2048 */
    uint64_t esp_sectors  = (uint64_t)esp_mb * 2048ULL;
    uint64_t esp_end      = esp_start + esp_sectors - 1ULL;
    uint64_t root_start   = align_up_u64(esp_end + 1ULL, GPT_ALIGN_SECTORS);
    uint64_t root_end     = last_usable;

    if (root_start >= root_end || (root_end - root_start + 1ULL) < (uint64_t)GPT_FMT_MIN_ROOT_MB * 2048ULL)
        return -ENOSPC;

    uint8_t disk_guid[16], esp_guid[16], root_guid[16];
    int rc = gen_guid_v4(io, disk_guid);
    if (rc < 0) return rc;
    rc = gen_guid_v4(io, esp_guid);
    if (rc < 0) return rc;
    rc = gen_guid_v4(io, root_guid);
    if (rc < 0) return rc;

    /* Build partition entry array (128 * 128 = 16 KiB) */
    uint8_t *entries = (uint8_t *)calloc(1, GPT_ARRAY_BYTES);
    if (!entries)
        return -ENOMEM;

    /* Partition 1: EFI System Partition */
    uint8_t *e0 = entries + 0 * GPT_ENTRY_SIZE;
    memcpy(e0 + 0,  kGuidEsp, 16);
    memcpy(e0 + 16, esp_guid, 16);
    diskfmt_put_le64(e0 + 32, esp_start);
    diskfmt_put_le64(e0 + 40, esp_end);
    diskfmt_put_le64(e0 + 48, 0ULL);
    write_utf16le_name(e0 + 56, "EFI System");

    /* Partition 2: OS01 Root */
    uint8_t *e1 = entries + 1 * GPT_ENTRY_SIZE;
    memcpy(e1 + 0,  kGuidLinuxFs, 16);
    memcpy(e1 + 16, root_guid, 16);
    diskfmt_put_le64(e1 + 32, root_start);
    diskfmt_put_le64(e1 + 40, root_end);
    diskfmt_put_le64(e1 + 48, 0ULL);
    write_utf16le_name(e1 + 56, "OS01 Root");

    uint32_t entries_crc = gpt_fmt_crc32(entries, GPT_ARRAY_BYTES);

    /* Protective MBR (LBA 0) */
    uint8_t mbr[GPT_SECTOR_SIZE];
    memset(mbr, 0, sizeof(mbr));
    uint8_t *pe = mbr + 446;
    pe[0] = 0x00;
    pe[1] = 0x00;
    pe[2] = 0x02;
    pe[3] = 0x00;
    pe[4] = 0xEE;
    pe[5] = 0xFF;
    pe[6] = 0xFF;
    pe[7] = 0xFF;
    diskfmt_put_le32(pe + 8, 1u);
    uint32_t mbr_size = (total_sectors - 1ULL > 0xFFFFFFFFULL)
                        ? 0xFFFFFFFFu
                        : (uint32_t)(total_sectors - 1ULL);
    diskfmt_put_le32(pe + 12, mbr_size);
    mbr[510] = 0x55;
    mbr[511] = 0xAA;

    /* Primary & Backup GPT Headers */
    uint8_t prim_hdr[GPT_SECTOR_SIZE];
    uint8_t back_hdr[GPT_SECTOR_SIZE];
    uint64_t backup_hdr_lba     = total_sectors - 1ULL;
    uint64_t backup_entries_lba = total_sectors - 1ULL - GPT_ARRAY_SECTORS;

    encode_gpt_header(prim_hdr, 1ULL, backup_hdr_lba,
                      first_usable, last_usable, disk_guid,
                      2ULL, entries_crc);
    encode_gpt_header(back_hdr, backup_hdr_lba, 1ULL,
                      first_usable, last_usable, disk_guid,
                      backup_entries_lba, entries_crc);

    /* Write Protective MBR, Primary Header, Primary Entries */
    rc = io->write_at(io->ctx, 0ULL, mbr, GPT_SECTOR_SIZE);
    if (rc < 0) goto done;
    rc = io->write_at(io->ctx, 1ULL * GPT_SECTOR_SIZE, prim_hdr, GPT_SECTOR_SIZE);
    if (rc < 0) goto done;
    rc = io->write_at(io->ctx, 2ULL * GPT_SECTOR_SIZE, entries, GPT_ARRAY_BYTES);
    if (rc < 0) goto done;

    /* Write Backup Entries and Backup Header */
    rc = io->write_at(io->ctx, backup_entries_lba * GPT_SECTOR_SIZE, entries, GPT_ARRAY_BYTES);
    if (rc < 0) goto done;
    rc = io->write_at(io->ctx, backup_hdr_lba * GPT_SECTOR_SIZE, back_hdr, GPT_SECTOR_SIZE);
    if (rc < 0) goto done;

    /* Wipe first 64 KiB of each new partition to clear stale filesystem signatures */
    uint64_t esp_bytes  = (esp_end - esp_start + 1ULL) * GPT_SECTOR_SIZE;
    uint64_t root_bytes = (root_end - root_start + 1ULL) * GPT_SECTOR_SIZE;
    rc = wipe_range(io, esp_start * GPT_SECTOR_SIZE,
                    esp_bytes < GPT_WIPE_BYTES ? esp_bytes : GPT_WIPE_BYTES);
    if (rc < 0) goto done;
    rc = wipe_range(io, root_start * GPT_SECTOR_SIZE,
                    root_bytes < GPT_WIPE_BYTES ? root_bytes : GPT_WIPE_BYTES);
    if (rc < 0) goto done;

    if (out) {
        out->total_sectors  = total_sectors;
        out->esp_start_lba  = esp_start;
        out->esp_end_lba    = esp_end;
        out->root_start_lba = root_start;
        out->root_end_lba   = root_end;
        memcpy(out->disk_guid, disk_guid, 16);
        memcpy(out->esp_guid,  esp_guid,  16);
        memcpy(out->root_guid, root_guid, 16);
    }

done:
    free(entries);
    return rc;
}
