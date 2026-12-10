/* @os01-test
 * id: test_ospkg_core
 * layer: host
 * subsystem: userland
 * timing: strict
 * tier: nightly
 * link: ospkg
 * scenarios: [user.ospkg.core]
 */

#include "ospkg.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void write_file_str(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    size_t len = strlen(s);
    assert(write(fd, s, len) == (ssize_t)len);
    close(fd);
}

/* Helper: build a raw POSIX ustar header */
static void make_tar_hdr(uint8_t hdr[512], const char *name, char typeflag,
                         uint64_t size, mode_t mode, const char *linkname)
{
    memset(hdr, 0, 512);
    snprintf((char *)hdr + 0, 100, "%s", name);
    snprintf((char *)hdr + 100, 8, "%07o", (unsigned)(mode & 07777u));
    snprintf((char *)hdr + 108, 8, "%07o", 0u);
    snprintf((char *)hdr + 116, 8, "%07o", 0u);
    snprintf((char *)hdr + 124, 12, "%011llo", (unsigned long long)size);
    snprintf((char *)hdr + 136, 12, "%011o", 0u);
    memset(hdr + 148, ' ', 8);
    hdr[156] = (uint8_t)typeflag;
    if (linkname) {
        snprintf((char *)hdr + 157, 100, "%s", linkname);
    }
    memcpy(hdr + 257, "ustar\0", 6);
    memcpy(hdr + 263, "00", 2);

    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += hdr[i];
    snprintf((char *)hdr + 148, 7, "%06o", sum);
    hdr[155] = ' ';
}

static void gzip_file(const char *tar_path, const char *gz_path)
{
    char cmd[1024];
    snprintf(cmd, sizeof(cmd), "gzip -n -c '%s' > '%s'", tar_path, gz_path);
    assert(system(cmd) == 0);
}

static void append_tar_reg(FILE *f, const char *name, const char *content, mode_t mode)
{
    uint8_t hdr[512];
    size_t len = strlen(content);
    make_tar_hdr(hdr, name, '0', len, mode, NULL);
    assert(fwrite(hdr, 1, 512, f) == 512);
    if (len > 0) {
        assert(fwrite(content, 1, len, f) == len);
        size_t pad = (512 - (len % 512)) % 512;
        if (pad > 0) {
            uint8_t z[512] = {0};
            assert(fwrite(z, 1, pad, f) == pad);
        }
    }
}

static void append_tar_eof(FILE *f)
{
    uint8_t z[1024] = {0};
    assert(fwrite(z, 1, sizeof(z), f) == sizeof(z));
}

static void test_semver(void)
{
    ospkg_ver_t a, b;
    assert(ospkg_parse_ver("0.1.0", &a) == 0);
    assert(ospkg_parse_ver("0.2.0", &b) == 0);
    assert(ospkg_cmp_ver(&a, &b) < 0);

    /* Leading zeros rejected */
    assert(ospkg_parse_ver("01.0.0", &a) != 0);
    assert(ospkg_parse_ver("1.02.0", &a) != 0);
    assert(ospkg_parse_ver("1.0.03", &a) != 0);
    assert(ospkg_parse_ver("1.0.0-rc0", &a) != 0);
    assert(ospkg_parse_ver("1.0.0-rc01", &a) != 0);

    /* -rc10 > -rc2, release > -rc99 */
    assert(ospkg_parse_ver("1.0.0-rc2", &a) == 0);
    assert(ospkg_parse_ver("1.0.0-rc10", &b) == 0);
    assert(ospkg_cmp_ver(&a, &b) < 0);

    assert(ospkg_parse_ver("1.0.0-rc99", &a) == 0);
    assert(ospkg_parse_ver("1.0.0", &b) == 0);
    assert(ospkg_cmp_ver(&a, &b) < 0);
}

static void test_index_parsing(void)
{
    const char *sha = "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855";
    char buf[4096];

    /* Valid with host arch preference over any and non-matching arch skipped */
    snprintf(buf, sizeof(buf),
             "# comment\n"
             "demo\t0.1.0\tany\tany\tuser\t100\t%s\tpackages/demo-any.tar.gz\t-\n"
             "demo\t0.2.0\tx86_64\tany\tuser\t200\t%s\tpackages/demo-x86.tar.gz\tlibc>=0.1.0\n"
             "onlyarm\t0.1.0\taarch64\trpi5\tkernel\t300\t%s\tpackages/k.tar.gz\t-\n",
             sha, sha, sha);
    ospkg_index_t idx;
    assert(ospkg_parse_index_buf(buf, strlen(buf), "x86_64", &idx) == 0);
    assert(idx.count == 1);
    assert(strcmp(idx.entries[0].name, "demo") == 0);
    assert(strcmp(idx.entries[0].version_str, "0.2.0") == 0);
    assert(strcmp(idx.entries[0].arch, "x86_64") == 0);
    ospkg_index_free(&idx);

    /* CRLF rejected */
    snprintf(buf, sizeof(buf),
             "demo\t0.1.0\tx86_64\tany\tuser\t100\t%s\tpackages/d.tar.gz\t-\r\n", sha);
    assert(ospkg_parse_index_buf(buf, strlen(buf), "x86_64", &idx) != 0);

    /* Duplicate (name, arch) rejected */
    snprintf(buf, sizeof(buf),
             "demo\t0.1.0\tx86_64\tany\tuser\t100\t%s\tpackages/d1.tar.gz\t-\n"
             "demo\t0.2.0\tx86_64\tany\tuser\t100\t%s\tpackages/d2.tar.gz\t-\n",
             sha, sha);
    assert(ospkg_parse_index_buf(buf, strlen(buf), "x86_64", &idx) != 0);

    /* Embedded NUL rejected */
    snprintf(buf, sizeof(buf),
             "demo\t0.1.0\tx86_64\tany\tuser\t100\t%s\tpackages/d.tar.gz\t-\n", sha);
    size_t n = strlen(buf);
    buf[n] = '\0';
    buf[n + 1] = '\n';
    assert(ospkg_parse_index_buf(buf, n + 2, "x86_64", &idx) != 0);

    /* sources.conf: single URL OK, 2 URLs rejected, shell metachar rejected */
    char url[OSPKG_MAX_URL];
    assert(ospkg_parse_sources_conf("http://10.0.2.2:8000/pkg-repo/\n", 31, url, sizeof(url)) == 0);
    assert(strcmp(url, "http://10.0.2.2:8000/pkg-repo") == 0);
    assert(ospkg_parse_sources_conf("http://a/x\nhttp://b/y\n", 22, url, sizeof(url)) != 0);
    assert(ospkg_parse_sources_conf("http://a/x;id\n", 14, url, sizeof(url)) != 0);
}

static void test_topo_sort(void)
{
    ospkg_index_entry_t e_user, e_lib, e_boot;
    memset(&e_user, 0, sizeof(e_user));
    memset(&e_lib, 0, sizeof(e_lib));
    memset(&e_boot, 0, sizeof(e_boot));

    strcpy(e_user.name, "monitor"); e_user.type = OSPKG_TYPE_USER;
    assert(ospkg_parse_deps("libc>=0.1.0", e_user.deps, OSPKG_MAX_DEPS, &e_user.dep_count) == 0);

    strcpy(e_lib.name, "libc"); e_lib.type = OSPKG_TYPE_LIB;
    strcpy(e_boot.name, "boot-x86"); e_boot.type = OSPKG_TYPE_BOOT;

    const ospkg_index_entry_t *items[3] = { &e_boot, &e_user, &e_lib };
    size_t order[3];
    assert(ospkg_topo_sort(items, 3, order) == 0);
    assert(items[order[0]] == &e_lib);
    assert(items[order[1]] == &e_user);
    assert(items[order[2]] == &e_boot);

    /* Cycle detection */
    assert(ospkg_parse_deps("monitor", e_lib.deps, OSPKG_MAX_DEPS, &e_lib.dep_count) == 0);
    assert(ospkg_topo_sort(items, 3, order) != 0);
}

static void test_pkginfo_and_ustar_security(void)
{
    /* PKGINFO closed key whitelist */
    ospkg_pkginfo_t pi;
    const char *good_pi =
        "pkg_format=1\n"
        "name=demo\n"
        "version=0.1.0\n"
        "arch=x86_64\n"
        "platform=any\n"
        "type=user\n"
        "reboot_required=0\n"
        "deps=-\n"
        "description=Demo app\n";
    assert(ospkg_parse_pkginfo_buf(good_pi, strlen(good_pi), &pi) == 0);
    assert(strcmp(pi.name, "demo") == 0);

    const char *unknown_key_pi =
        "pkg_format=1\nname=demo\nversion=0.1.0\narch=x86_64\nplatform=any\n"
        "type=user\nreboot_required=0\ndeps=-\nrogue=1\n";
    assert(ospkg_parse_pkginfo_buf(unknown_key_pi, strlen(unknown_key_pi), &pi) != 0);

    const char *bad_kernel_pi =
        "pkg_format=1\nname=k\nversion=0.1.0\narch=x86_64\nplatform=x86_64-uefi\n"
        "type=kernel\nreboot_required=0\ndeps=-\n";
    assert(ospkg_parse_pkginfo_buf(bad_kernel_pi, strlen(bad_kernel_pi), &pi) != 0);

    /* Create temp dir for ustar tests */
    char tmpdir[] = "/tmp/ospkg_core_XXXXXX";
    assert(mkdtemp(tmpdir) != NULL);

    char proc_dir[OSPKG_MAX_PATH];
    snprintf(proc_dir, sizeof(proc_dir), "%s/proc", tmpdir);
    assert(ospkg_mkdir_p(proc_dir, 0755) == 0);
    char p_plat[OSPKG_MAX_PATH], p_bid[OSPKG_MAX_PATH];
    snprintf(p_plat, sizeof(p_plat), "%s/proc/platform", tmpdir);
    snprintf(p_bid, sizeof(p_bid), "%s/proc/boot_id", tmpdir);
    write_file_str(p_plat, "x86_64-uefi\n");
    write_file_str(p_bid, "boot-1\n");

    setenv("OSPKG_ARCH", "x86_64", 1);
    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, tmpdir);

    char tar_p[OSPKG_MAX_PATH], gz_p[OSPKG_MAX_PATH], stg_p[OSPKG_MAX_PATH];
    snprintf(tar_p, sizeof(tar_p), "%s/test.tar", tmpdir);
    snprintf(gz_p, sizeof(gz_p), "%s/test.tar.gz", tmpdir);
    snprintf(stg_p, sizeof(stg_p), "%s/stage", tmpdir);

    /* 1. Zip-Slip ("rootfs/../etc/pwn") rejected */
    FILE *f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    append_tar_reg(f, "rootfs/../etc/pwn", "bad", 0644);
    append_tar_eof(f);
    fclose(f);
    gzip_file(tar_p, gz_p);

    ospkg_file_list_t fl;
    assert(ospkg_verify_and_stage_pkg(&ctx, gz_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

    /* 2. Symlink entry rejected */
    f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    uint8_t sym_hdr[512];
    make_tar_hdr(sym_hdr, "rootfs/usr/bin/link", '2', 0, 0777, "/etc/passwd");
    assert(fwrite(sym_hdr, 1, 512, f) == 512);
    append_tar_eof(f);
    fclose(f);
    gzip_file(tar_p, gz_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, gz_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

    /* 3. user package touching /boot/ rejected */
    f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    append_tar_reg(f, "rootfs/boot/KERNEL.BIN", "bad", 0644);
    append_tar_eof(f);
    fclose(f);
    gzip_file(tar_p, gz_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, gz_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

    /* 4. Valid user package accepted */
    f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    append_tar_reg(f, "rootfs/usr/bin/demo", "hello-v1", 0755);
    append_tar_eof(f);
    fclose(f);
    gzip_file(tar_p, gz_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, gz_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_OK);
    assert(fl.count == 1);
    assert(strcmp(fl.entries[0].path, "/usr/bin/demo") == 0);
    ospkg_file_list_free(&fl);

    /* 5. Lock tests: fallback link() lock + stale boot_id recovery */
    setenv("OSPKG_TEST_FORCE_LINK_LOCK", "1", 1);
    ospkg_lock_t lk1, lk2;
    assert(ospkg_lock_acquire(&ctx, &lk1) == OSPKG_OK);
    assert(ospkg_lock_acquire(&ctx, &lk2) == OSPKG_ERR_LOCK);
    ospkg_lock_release(&lk1);

    /* Simulate stale lock from previous boot */
    char lp[OSPKG_MAX_PATH];
    assert(ospkg_pkg_path(&ctx, "lock", lp, sizeof(lp)) == 0);
    write_file_str(lp, "pid=1\nboot_id=old-boot-0\n");
    assert(ospkg_lock_acquire(&ctx, &lk1) == OSPKG_OK);
    ospkg_lock_release(&lk1);
    unsetenv("OSPKG_TEST_FORCE_LINK_LOCK");

    ospkg_rm_rf(tmpdir);
}

int main(void)
{
    test_semver();
    test_index_parsing();
    test_topo_sort();
    test_pkginfo_and_ustar_security();
    printf("PASS: test_ospkg_core\n");
    return 0;
}
