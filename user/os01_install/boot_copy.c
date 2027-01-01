#include "os01_install.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

int os01_install_mkdir_p(const char *path, mode_t mode)
{
    if (!path || !path[0]) return -1;
    char buf[OS01_INSTALL_MAX_PATH];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) return -1;
    memcpy(buf, path, len + 1);

    for (char *p = buf + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(buf, mode) != 0 && errno != EEXIST) {
                return -1;
            }
            *p = '/';
        }
    }
    if (mkdir(buf, mode) != 0 && errno != EEXIST) {
        return -1;
    }
    return 0;
}

static int ensure_parent_dir(const char *path, mode_t mode)
{
    char buf[OS01_INSTALL_MAX_PATH];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) return -1;
    memcpy(buf, path, len + 1);
    char *sl = strrchr(buf, '/');
    if (!sl || sl == buf) return 0;
    *sl = '\0';
    return os01_install_mkdir_p(buf, mode);
}

int os01_install_copy_file(const char *src, const char *dst, mode_t mode)
{
    if (!src || !dst) return -1;
    if (ensure_parent_dir(dst, 0755) != 0) return -1;

    int in_fd = open(src, O_RDONLY);
    if (in_fd < 0) return -1;

    int out_fd = open(dst, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (out_fd < 0) {
        close(in_fd);
        return -1;
    }

    char buf[8192];
    for (;;) {
        ssize_t r = read(in_fd, buf, sizeof(buf));
        if (r < 0) {
            if (errno == EINTR) continue;
            close(in_fd);
            close(out_fd);
            return -1;
        }
        if (r == 0) break;
        size_t off = 0;
        while (off < (size_t)r) {
            ssize_t w = write(out_fd, buf + off, (size_t)r - off);
            if (w < 0) {
                if (errno == EINTR) continue;
                close(in_fd);
                close(out_fd);
                return -1;
            }
            off += (size_t)w;
        }
    }

    int rc = 0;
    if (fchmod(out_fd, mode) != 0 && errno != ENOSYS && errno != EPERM) {
        /* FAT32 does not support POSIX chmod; ignore ENOSYS/EPERM */
        rc = 0;
    }
    if (fsync(out_fd) != 0 && errno != EINVAL && errno != ENOSYS) {
        rc = -1;
    }
    if (close(out_fd) != 0) rc = -1;
    close(in_fd);
    return rc;
}

int os01_install_create_skeleton(const char *mnt_root)
{
    if (!mnt_root || !mnt_root[0]) return -1;

    static const char *const kDirs[] = {
        "/dev",
        "/proc",
        "/tmp",
        "/mnt",
        "/boot",
        "/home",
        "/opt",
        "/opt/test",
        "/etc",
        "/etc/dropbear",
        "/var",
        "/var/lib",
        "/var/lib/pkg",
        "/var/lib/pkg/files",
        "/var/lib/pkg/meta",
        "/var/log",
        "/bin",
        "/lib",
        "/usr",
    };

    for (size_t i = 0; i < sizeof(kDirs) / sizeof(kDirs[0]); i++) {
        char full[OS01_INSTALL_MAX_PATH];
        int n = snprintf(full, sizeof(full), "%s%s", mnt_root, kDirs[i]);
        if (n < 0 || (size_t)n >= sizeof(full)) return -1;
        mode_t m = (strcmp(kDirs[i], "/tmp") == 0) ? 01777 : 0755;
        if (os01_install_mkdir_p(full, m) != 0) return -1;
        if (strcmp(kDirs[i], "/tmp") == 0) {
            (void)chmod(full, 01777);
        }
    }
    return 0;
}

static int find_first_existing(const char *base_dir, const char *const *rels,
                               size_t count, char *out, size_t out_sz)
{
    for (size_t i = 0; i < count; i++) {
        int n = snprintf(out, out_sz, "%s/%s", base_dir, rels[i]);
        if (n < 0 || (size_t)n >= out_sz) continue;
        struct stat st;
        if (stat(out, &st) == 0 && S_ISREG(st.st_mode)) {
            return 0;
        }
    }
    return -1;
}

static int copy_boot_item(const char *src_boot_dir, const char *dst_boot_dir,
                          const char *const *src_cands, size_t cand_count,
                          const char *dst_rel, bool required)
{
    char src[OS01_INSTALL_MAX_PATH];
    if (find_first_existing(src_boot_dir, src_cands, cand_count, src, sizeof(src)) != 0) {
        if (!required) return 0;
        fprintf(stderr, "os01-install: missing required boot file %s/%s\n",
                src_boot_dir, src_cands[0]);
        return -1;
    }

    char dst[OS01_INSTALL_MAX_PATH];
    int n = snprintf(dst, sizeof(dst), "%s/%s", dst_boot_dir, dst_rel);
    if (n < 0 || (size_t)n >= sizeof(dst)) return -1;

    if (os01_install_copy_file(src, dst, 0644) != 0) {
        fprintf(stderr, "os01-install: failed to copy %s -> %s: %s\n",
                src, dst, strerror(errno));
        return -1;
    }
    return 0;
}

int os01_install_boot_copy(const char *src_boot_dir, const char *dst_boot_dir,
                           const char *arch)
{
    if (!src_boot_dir || !dst_boot_dir || !arch) return -1;

    char efi_dir[OS01_INSTALL_MAX_PATH];
    int n = snprintf(efi_dir, sizeof(efi_dir), "%s/EFI/BOOT", dst_boot_dir);
    if (n < 0 || (size_t)n >= sizeof(efi_dir)) return -1;
    if (os01_install_mkdir_p(efi_dir, 0755) != 0) {
        fprintf(stderr, "os01-install: failed to create %s: %s\n",
                efi_dir, strerror(errno));
        return -1;
    }

    if (strcmp(arch, "aarch64") == 0) {
        static const char *const kEfi[] = {
            "EFI/BOOT/BOOTAA64.EFI", "efi/boot/bootaa64.efi", "EFI/BOOT/bootaa64.efi"
        };
        static const char *const kKern[] = { "kernel.elf", "KERNEL.ELF" };
        static const char *const kCfg[]  = { "config.txt", "CONFIG.TXT" };

        if (copy_boot_item(src_boot_dir, dst_boot_dir, kEfi, 3,
                           "EFI/BOOT/BOOTAA64.EFI", true) != 0) return -1;
        if (copy_boot_item(src_boot_dir, dst_boot_dir, kKern, 2,
                           "kernel.elf", true) != 0) return -1;
        if (copy_boot_item(src_boot_dir, dst_boot_dir, kCfg, 2,
                           "config.txt", false) != 0) return -1;
        return 0;
    }

    if (strcmp(arch, "x86_64") == 0) {
        static const char *const kEfi[] = {
            "EFI/BOOT/BOOTX64.EFI", "efi/boot/bootx64.efi", "EFI/BOOT/bootx64.efi"
        };
        static const char *const kKern[] = { "kernel.bin", "KERNEL.BIN" };

        if (copy_boot_item(src_boot_dir, dst_boot_dir, kEfi, 3,
                           "EFI/BOOT/BOOTX64.EFI", true) != 0) return -1;
        if (copy_boot_item(src_boot_dir, dst_boot_dir, kKern, 2,
                           "kernel.bin", true) != 0) return -1;
        return 0;
    }

    fprintf(stderr, "os01-install: unsupported architecture '%s'\n", arch);
    return -1;
}

int os01_install_partition_paths(const char *dev_path,
                                 char *out_p1, size_t p1_sz,
                                 char *out_p2, size_t p2_sz)
{
    if (!dev_path || !dev_path[0] || !out_p1 || !out_p2) return -1;
    size_t len = strlen(dev_path);
    const char *sep = isdigit((unsigned char)dev_path[len - 1]) ? "p" : "";
    int n1 = snprintf(out_p1, p1_sz, "%s%s1", dev_path, sep);
    int n2 = snprintf(out_p2, p2_sz, "%s%s2", dev_path, sep);
    if (n1 < 0 || (size_t)n1 >= p1_sz || n2 < 0 || (size_t)n2 >= p2_sz) {
        return -1;
    }
    return 0;
}

bool os01_install_check_capacity(uint64_t total_bytes, uint32_t esp_mb)
{
    if (esp_mb < OS01_INSTALL_MIN_ESP_MB) return false;
    uint64_t min_bytes = ((uint64_t)esp_mb + (uint64_t)OS01_INSTALL_MIN_ROOT_MB) * 1024ULL * 1024ULL;
    return total_bytes >= min_bytes;
}
