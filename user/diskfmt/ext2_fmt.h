#ifndef OS01_DISKFMT_EXT2_FMT_H
#define OS01_DISKFMT_EXT2_FMT_H

#include "diskfmt_io.h"
#include <stdint.h>

typedef struct ext2_fmt_opts {
    const char *label; /* Optional volume label (up to 16 bytes), NULL -> "OS01_ROOT" */
    uint32_t    now_epoch; /* Optional Unix timestamp (0 -> default constant) */
} ext2_fmt_opts_t;

typedef struct ext2_fmt_result {
    uint32_t block_size;
    uint32_t total_blocks;
    uint32_t num_groups;
    uint32_t blocks_per_group;
    uint32_t inodes_per_group;
    uint32_t total_inodes;
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint8_t  uuid[16];
} ext2_fmt_result_t;

int ext2_fmt_format(const diskfmt_io_t *io,
                    const ext2_fmt_opts_t *opts,
                    ext2_fmt_result_t *out);

#endif /* OS01_DISKFMT_EXT2_FMT_H */
