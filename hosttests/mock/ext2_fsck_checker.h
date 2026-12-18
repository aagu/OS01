/* hosttests/mock/ext2_fsck_checker.h
 *
 * Pure-C in-process ext2 structural consistency checker (Tier-1 crash
 * invariants + Tier-2 clean-checkpoint exact accounting) and production
 * VFS remount-and-walk verifier for VER-2.
 */
#ifndef OS01_HOSTTEST_EXT2_FSCK_CHECKER_H
#define OS01_HOSTTEST_EXT2_FSCK_CHECKER_H

#include <stddef.h>
#include <stdint.h>

typedef enum {
    EXT2_CHK_CRASH = 0,  /* Enforce Tier-1 invariants + bounded leak limits */
    EXT2_CHK_CLEAN = 1,  /* Enforce Tier-1 + all Tier-2 exact accounting */
} ext2_check_mode_t;

typedef struct {
    int      ok;
    uint32_t tier1_errors;
    uint32_t tier2_errors;
    uint32_t reachable_inodes;
    uint32_t reachable_dirs;
    uint32_t leaked_inodes;  /* non-reserved, bitmap=1, unreachable */
    uint32_t leaked_blocks;  /* non-metadata, bitmap=1, unreferenced */
    char     first_err[192];
} ext2_check_report_t;

int ext2_check_image(const uint8_t *img,
                     size_t img_bytes,
                     ext2_check_mode_t mode,
                     uint32_t max_leaked_inodes,
                     uint32_t max_leaked_blocks,
                     ext2_check_report_t *out);

int ext2_check_remount_and_walk(const uint8_t *img,
                                size_t img_bytes,
                                uint32_t *out_files_read,
                                uint32_t *out_dirs_walked,
                                char *err_buf,
                                size_t err_buf_sz);

#endif /* OS01_HOSTTEST_EXT2_FSCK_CHECKER_H */
