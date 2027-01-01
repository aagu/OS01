#ifndef OS01_DISKFMT_FAT32_FMT_H
#define OS01_DISKFMT_FAT32_FMT_H

#include "diskfmt_io.h"
#include <stdint.h>

typedef struct fat32_fmt_opts {
    const char *label; /* Optional volume label (up to 11 ASCII chars), NULL -> "OS01_ESP" */
} fat32_fmt_opts_t;

typedef struct fat32_fmt_result {
    uint32_t total_sectors;
    uint32_t sectors_per_cluster;
    uint32_t fat_sectors;
    uint32_t cluster_count;
    uint32_t volume_id;
} fat32_fmt_result_t;

int fat32_fmt_format(const diskfmt_io_t *io,
                     const fat32_fmt_opts_t *opts,
                     fat32_fmt_result_t *out);

#endif /* OS01_DISKFMT_FAT32_FMT_H */
