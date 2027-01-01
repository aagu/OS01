/* @os01-test
 * id: test_os01_install
 * layer: host
 * subsystem: fs
 * timing: strict
 * tier: pr
 * link: os01-install
 * scenarios: [fs.os01_install.core]
 */
#include "test_framework.h"
#include "os01_install.h"
#include "image_sets_gen.h"

#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int write_text_file(const char *path, const char *content, mode_t mode) {
    char parent[512];
    snprintf(parent, sizeof(parent), "%s", path);
    char *slash = strrchr(parent, '/');
    if (slash && slash != parent) {
        *slash = '\0';
        if (os01_install_mkdir_p(parent, 0755) != 0) return -1;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, mode);
    if (fd < 0) return -1;
    size_t len = strlen(content);
    ssize_t wr = write(fd, content, len);
    close(fd);
    return (wr == (ssize_t)len) ? 0 : -1;
}

static int read_text_file(const char *path, char *buf, size_t buf_sz) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, buf_sz - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return 0;
}

static bool path_exists(const char *path) {
    struct stat st;
    return lstat(path, &st) == 0;
}

static void rm_rf(const char *dir) {
    char cmd[640];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", dir);
    int rc = system(cmd);
    (void)rc;
}

static void test_profile_lookup(void) {
    const os01_install_profile_t *p_base = os01_install_find_profile("base");
    const os01_install_profile_t *p_ssh = os01_install_find_profile("ssh");
    const os01_install_profile_t *p_desktop = os01_install_find_profile("desktop");
    const os01_install_profile_t *p_compat = os01_install_find_profile("compat");
    const os01_install_profile_t *p_none = os01_install_find_profile("nonexistent");

    assert_true(p_base != NULL);
    assert_true(p_ssh != NULL);
    assert_true(p_desktop != NULL);
    assert_true(p_compat != NULL);
    assert_true(p_none == NULL);

    assert_true(p_base->count > 0);
    assert_true(p_ssh->count > p_base->count);
    assert_true(p_desktop->count > p_base->count);

    bool found_busybox = false;
    bool found_ospkg = false;
    for (size_t i = 0; i < p_base->count; i++) {
        if (strcmp(p_base->packages[i], "busybox") == 0) found_busybox = true;
        if (strcmp(p_base->packages[i], "ospkg") == 0) found_ospkg = true;
    }
    assert_true(found_busybox);
    assert_true(found_ospkg);
}

static void test_partition_paths_and_capacity(void) {
    char p1[128], p2[128];

    assert_eq(os01_install_partition_paths("/dev/usbb", p1, sizeof(p1), p2, sizeof(p2)), 0);
    assert_eq(strcmp(p1, "/dev/usbb1"), 0);
    assert_eq(strcmp(p2, "/dev/usbb2"), 0);

    assert_eq(os01_install_partition_paths("/dev/nvme0n1", p1, sizeof(p1), p2, sizeof(p2)), 0);
    assert_eq(strcmp(p1, "/dev/nvme0n1p1"), 0);
    assert_eq(strcmp(p2, "/dev/nvme0n1p2"), 0);

    assert_eq(os01_install_partition_paths("/dev/mmcblk0", p1, sizeof(p1), p2, sizeof(p2)), 0);
    assert_eq(strcmp(p1, "/dev/mmcblk0p1"), 0);
    assert_eq(strcmp(p2, "/dev/mmcblk0p2"), 0);

    /* Minimum capacity = (esp_mb + 64) MiB */
    uint64_t mib = 1024ULL * 1024ULL;
    assert_true(os01_install_check_capacity(128ULL * mib, 64));
    assert_false(os01_install_check_capacity(127ULL * mib, 64));
    assert_true(os01_install_check_capacity(96ULL * mib, 32));
    assert_false(os01_install_check_capacity(95ULL * mib, 32));
}

static void test_skeleton_creation(void) {
    char tmp[] = "/tmp/os01_inst_skel_XXXXXX";
    assert_true(mkdtemp(tmp) != NULL);

    assert_eq(os01_install_create_skeleton(tmp), 0);

    const char *dirs[] = {
        "dev", "proc", "tmp", "mnt", "boot", "home",
        "opt", "opt/test", "etc", "etc/dropbear",
        "var", "var/lib", "var/lib/pkg", "var/lib/pkg/files",
        "var/lib/pkg/meta", "var/log", "bin", "lib", "usr"
    };
    char p[512];
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); i++) {
        snprintf(p, sizeof(p), "%s/%s", tmp, dirs[i]);
        struct stat st;
        assert_eq(stat(p, &st), 0);
        assert_true(S_ISDIR(st.st_mode));
    }

    snprintf(p, sizeof(p), "%s/tmp", tmp);
    struct stat st_tmp;
    assert_eq(stat(p, &st_tmp), 0);
    assert_eq(st_tmp.st_mode & 07777, 01777);

    rm_rf(tmp);
}

static void test_boot_copy_aarch64_and_x86_64(void) {
    char src[] = "/tmp/os01_inst_bsrc_XXXXXX";
    char dst[] = "/tmp/os01_inst_bdst_XXXXXX";
    assert_true(mkdtemp(src) != NULL);
    assert_true(mkdtemp(dst) != NULL);

    char p[512], buf[64];

    /* aarch64: lowercase kernel.elf + config.txt */
    snprintf(p, sizeof(p), "%s/EFI/BOOT/BOOTAA64.EFI", src);
    assert_eq(write_text_file(p, "AA64_EFI_PAYLOAD", 0644), 0);
    snprintf(p, sizeof(p), "%s/kernel.elf", src);
    assert_eq(write_text_file(p, "AA64_KERNEL_ELF", 0644), 0);
    snprintf(p, sizeof(p), "%s/config.txt", src);
    assert_eq(write_text_file(p, "console=ttyAMA0\n", 0644), 0);

    assert_eq(os01_install_boot_copy(src, dst, "aarch64"), 0);

    snprintf(p, sizeof(p), "%s/EFI/BOOT/BOOTAA64.EFI", dst);
    assert_eq(read_text_file(p, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "AA64_EFI_PAYLOAD"), 0);
    snprintf(p, sizeof(p), "%s/kernel.elf", dst);
    assert_eq(read_text_file(p, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "AA64_KERNEL_ELF"), 0);
    snprintf(p, sizeof(p), "%s/config.txt", dst);
    assert_eq(read_text_file(p, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "console=ttyAMA0\n"), 0);

    /* x86_64: uppercase KERNEL.BIN fallback */
    char src2[] = "/tmp/os01_inst_xsrc_XXXXXX";
    char dst2[] = "/tmp/os01_inst_xdst_XXXXXX";
    assert_true(mkdtemp(src2) != NULL);
    assert_true(mkdtemp(dst2) != NULL);

    snprintf(p, sizeof(p), "%s/EFI/BOOT/BOOTX64.EFI", src2);
    assert_eq(write_text_file(p, "X64_EFI_PAYLOAD", 0644), 0);
    snprintf(p, sizeof(p), "%s/KERNEL.BIN", src2);
    assert_eq(write_text_file(p, "X64_KERNEL_BIN", 0644), 0);

    assert_eq(os01_install_boot_copy(src2, dst2, "x86_64"), 0);

    snprintf(p, sizeof(p), "%s/EFI/BOOT/BOOTX64.EFI", dst2);
    assert_eq(read_text_file(p, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "X64_EFI_PAYLOAD"), 0);
    snprintf(p, sizeof(p), "%s/kernel.bin", dst2);
    assert_eq(read_text_file(p, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "X64_KERNEL_BIN"), 0);

    /* Missing kernel fails */
    char empty_src[] = "/tmp/os01_inst_esrc_XXXXXX";
    assert_true(mkdtemp(empty_src) != NULL);
    assert_eq(os01_install_boot_copy(empty_src, dst2, "x86_64"), -1);

    rm_rf(src);
    rm_rf(dst);
    rm_rf(src2);
    rm_rf(dst2);
    rm_rf(empty_src);
}

static void test_live_clone_whitelist_and_exclusions(void) {
    char src[] = "/tmp/os01_inst_lsrc_XXXXXX";
    char dst[] = "/tmp/os01_inst_ldst_XXXXXX";
    assert_true(mkdtemp(src) != NULL);
    assert_true(mkdtemp(dst) != NULL);

    assert_eq(os01_install_create_skeleton(dst), 0);

    char p[512], link_target[256], buf[128];

    /* Populate mock live root */
    snprintf(p, sizeof(p), "%s/var/lib/pkg/installed.db", src);
    assert_eq(write_text_file(p, "busybox\t1.37.0-1\t100\n", 0644), 0);

    snprintf(p, sizeof(p), "%s/var/lib/pkg/files/busybox.list", src);
    assert_eq(write_text_file(p, "/bin/busybox\n/bin/sh\n", 0644), 0);

    snprintf(p, sizeof(p), "%s/bin/busybox", src);
    assert_eq(write_text_file(p, "BUSYBOX_ELF", 0755), 0);

    snprintf(p, sizeof(p), "%s/bin/sh", src);
    assert_eq(symlink("busybox", p), 0);

    /* Legacy system.list location at var/lib/pkg/system.list */
    snprintf(p, sizeof(p), "%s/var/lib/pkg/system.list", src);
    assert_eq(write_text_file(p, "/etc/inittab\n", 0644), 0);

    snprintf(p, sizeof(p), "%s/etc/inittab", src);
    assert_eq(write_text_file(p, "::respawn:/bin/sh\n", 0644), 0);

    /* meta & repo.conf */
    snprintf(p, sizeof(p), "%s/var/lib/pkg/meta/dropbear.startup", src);
    assert_eq(write_text_file(p, "::once:/bin/dropbear\n", 0644), 0);

    snprintf(p, sizeof(p), "%s/etc/ospkg/repo.conf", src);
    assert_eq(write_text_file(p, "url=https://example.invalid/os01\n", 0644), 0);

    /* Runtime state that MUST be excluded */
    snprintf(p, sizeof(p), "%s/var/lib/pkg/cache/foo.opk", src);
    assert_eq(write_text_file(p, "CACHE", 0644), 0);
    snprintf(p, sizeof(p), "%s/var/lib/pkg/backup/old", src);
    assert_eq(write_text_file(p, "BACKUP", 0644), 0);
    snprintf(p, sizeof(p), "%s/var/lib/pkg/txn.log", src);
    assert_eq(write_text_file(p, "TXN", 0644), 0);
    snprintf(p, sizeof(p), "%s/var/lib/pkg/reboot_pending", src);
    assert_eq(write_text_file(p, "1", 0644), 0);
    snprintf(p, sizeof(p), "%s/var/lib/pkg/lock", src);
    assert_eq(write_text_file(p, "123", 0644), 0);
    snprintf(p, sizeof(p), "%s/var/log/messages", src);
    assert_eq(write_text_file(p, "LOG", 0644), 0);
    snprintf(p, sizeof(p), "%s/etc/dropbear/dropbear_ed25519_host_key", src);
    assert_eq(write_text_file(p, "SECRET_KEY", 0600), 0);

    /* Execute live clone */
    assert_eq(os01_install_live_clone(src, dst), 0);

    /* Verify whitelisted files & symlink */
    snprintf(p, sizeof(p), "%s/bin/busybox", dst);
    assert_eq(read_text_file(p, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "BUSYBOX_ELF"), 0);

    snprintf(p, sizeof(p), "%s/bin/sh", dst);
    ssize_t ln = readlink(p, link_target, sizeof(link_target) - 1);
    assert_true(ln > 0);
    link_target[ln] = '\0';
    assert_eq(strcmp(link_target, "busybox"), 0);

    snprintf(p, sizeof(p), "%s/etc/inittab", dst);
    assert_eq(read_text_file(p, buf, sizeof(buf)), 0);
    assert_eq(strcmp(buf, "::respawn:/bin/sh\n"), 0);

    /* Verify canonical files/system.list written */
    snprintf(p, sizeof(p), "%s/var/lib/pkg/files/system.list", dst);
    assert_true(path_exists(p));

    snprintf(p, sizeof(p), "%s/var/lib/pkg/meta/dropbear.startup", dst);
    assert_true(path_exists(p));

    snprintf(p, sizeof(p), "%s/etc/ospkg/repo.conf", dst);
    assert_true(path_exists(p));

    /* Verify runtime state was NOT cloned */
    snprintf(p, sizeof(p), "%s/var/lib/pkg/cache/foo.opk", dst);
    assert_false(path_exists(p));
    snprintf(p, sizeof(p), "%s/var/lib/pkg/backup/old", dst);
    assert_false(path_exists(p));
    snprintf(p, sizeof(p), "%s/var/lib/pkg/txn.log", dst);
    assert_false(path_exists(p));
    snprintf(p, sizeof(p), "%s/var/lib/pkg/reboot_pending", dst);
    assert_false(path_exists(p));
    snprintf(p, sizeof(p), "%s/var/lib/pkg/lock", dst);
    assert_false(path_exists(p));
    snprintf(p, sizeof(p), "%s/var/log/messages", dst);
    assert_false(path_exists(p));
    snprintf(p, sizeof(p), "%s/etc/dropbear/dropbear_ed25519_host_key", dst);
    assert_false(path_exists(p));

    rm_rf(src);
    rm_rf(dst);
}

HOST_CASE(os01_install, profile_lookup, NULL, test_profile_lookup, NULL);
HOST_CASE(os01_install, partition_paths_and_capacity, NULL, test_partition_paths_and_capacity, NULL);
HOST_CASE(os01_install, skeleton_creation, NULL, test_skeleton_creation, NULL);
HOST_CASE(os01_install, boot_copy_aarch64_and_x86_64, NULL, test_boot_copy_aarch64_and_x86_64, NULL);
HOST_CASE(os01_install, live_clone_whitelist_and_exclusions, NULL, test_live_clone_whitelist_and_exclusions, NULL);
HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
