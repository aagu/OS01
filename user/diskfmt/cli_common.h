#ifndef OS01_DISKFMT_CLI_COMMON_H
#define OS01_DISKFMT_CLI_COMMON_H

#include "diskfmt_io.h"
#include <stdbool.h>
#include <stdint.h>

typedef struct diskfmt_fd_target {
    int      fd;
    uint64_t total_bytes;
    uint32_t sector_size;
    bool     is_image_file;
} diskfmt_fd_target_t;

/*
 * Checks /proc/mounts and /proc/block safety rules:
 * - Refuses if target or any child partition (when target is a disk) is mounted.
 * - If require_disk is true, refuses unless /proc/block reports TYPE == "disk".
 * - If require_disk is false and !allow_disk, refuses if /proc/block reports TYPE == "disk".
 * Returns 0 if safe, -1 with diagnostic printed to stderr otherwise.
 */
int diskfmt_cli_check_target(const char *prog, const char *dev_path,
                             bool require_disk, bool allow_disk);

/*
 * Prompts for "yes" on TTY if !assume_yes; fails immediately if stdin is not a TTY.
 */
int diskfmt_cli_confirm(const char *prog, const char *action,
                        const char *dev_path, uint64_t total_bytes,
                        bool assume_yes);

/*
 * Opens a block device (using BLKGETSIZE64/BLKSSZGET) or an image file (using fstat).
 */
int diskfmt_cli_open(const char *prog, const char *path, bool image_file,
                     diskfmt_fd_target_t *target, diskfmt_io_t *io);

/*
 * Flushes (fsync), optionally calls BLKRRPART (when reread_parts && !image_file), and closes fd.
 */
int diskfmt_cli_finish(const char *prog, diskfmt_fd_target_t *target, bool reread_parts);

#endif /* OS01_DISKFMT_CLI_COMMON_H */
