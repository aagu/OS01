#ifndef OS01_INSTALL_H
#define OS01_INSTALL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define OS01_INSTALL_MAX_PATH 512
#define OS01_INSTALL_MIN_ESP_MB 32u
#define OS01_INSTALL_DEFAULT_ESP_MB 64u
#define OS01_INSTALL_MIN_ROOT_MB 64u

/* Create directory hierarchy (mkdir -p). Returns 0 on success, -1 on error. */
int os01_install_mkdir_p(const char *path, mode_t mode);

/* Copy a regular file preserving mode; creates parent dirs as needed. */
int os01_install_copy_file(const char *src, const char *dst, mode_t mode);

/* Create OS01 target root skeleton directories matching tools/pkg/compose.py. */
int os01_install_create_skeleton(const char *mnt_root);

/*
 * Copy architecture-specific /boot artifacts (UEFI loader, kernel, config)
 * from src_boot_dir to dst_boot_dir.
 * arch must be "aarch64" or "x86_64".
 */
int os01_install_boot_copy(const char *src_boot_dir, const char *dst_boot_dir,
                           const char *arch);

/*
 * Whitelist-clone installed OS01 packages and metadata from src_root to dst_root:
 * copies files/symlinks listed in installed.db, files/<pkg>.list, system.list
 * (checking both files/system.list and legacy system.list, writing canonical
 * <dst>/var/lib/pkg/files/system.list), meta/<files>, and /etc/ospkg/repo.conf.
 * Excludes runtime state (cache, backup, txn.log, reboot_pending, lock,
 * /var/log/<files>, /etc/dropbear/<host_keys>).
 */
int os01_install_live_clone(const char *src_root, const char *dst_root);

/*
 * Derive partition 1 and partition 2 device paths from a whole-disk path.
 * E.g. "/dev/usbb" -> "/dev/usbb1", "/dev/usbb2";
 *      "/dev/nvme0n1" -> "/dev/nvme0n1p1", "/dev/nvme0n1p2".
 */
int os01_install_partition_paths(const char *dev_path,
                                 char *out_p1, size_t p1_sz,
                                 char *out_p2, size_t p2_sz);

/*
 * Check minimum capacity requirement: total_bytes >= (esp_mb + 64) MiB.
 */
bool os01_install_check_capacity(uint64_t total_bytes, uint32_t esp_mb);

#endif /* OS01_INSTALL_H */
