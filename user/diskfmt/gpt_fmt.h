#ifndef OS01_DISKFMT_GPT_FMT_H
#define OS01_DISKFMT_GPT_FMT_H

#include "diskfmt_io.h"
#include <stdint.h>

#define GPT_FMT_MIN_DISK_MB   128u
#define GPT_FMT_MIN_ESP_MB     34u
#define GPT_FMT_MIN_ROOT_MB    32u
#define GPT_FMT_DEFAULT_ESP_MB 64u

typedef struct gpt_esp_ext2_opts {
    uint32_t esp_mb; /* 0 means default (64 MiB) */
} gpt_esp_ext2_opts_t;

typedef struct gpt_esp_ext2_result {
    uint64_t total_sectors;
    uint64_t esp_start_lba;
    uint64_t esp_end_lba;
    uint64_t root_start_lba;
    uint64_t root_end_lba;
    uint8_t  disk_guid[16];
    uint8_t  esp_guid[16];
    uint8_t  root_guid[16];
} gpt_esp_ext2_result_t;

uint32_t gpt_fmt_crc32(const void *data, size_t len);

/*
 * Writes Protective MBR + Primary GPT + Backup GPT with:
 *   Partition 1: EFI System Partition (FAT32-ready, 1 MiB aligned)
 *   Partition 2: Linux Filesystem / OS01 Root (1 MiB aligned to last_usable_lba)
 * Also zeroes the first 64 KiB of each partition to wipe stale superblocks/BPBs.
 * Returns 0 on success, negative errno on failure.
 */
int gpt_fmt_esp_ext2(const diskfmt_io_t *io,
                     const gpt_esp_ext2_opts_t *opts,
                     gpt_esp_ext2_result_t *out);

#endif /* OS01_DISKFMT_GPT_FMT_H */
