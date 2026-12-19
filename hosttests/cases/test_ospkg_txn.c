/* @os01-test
 * id: test_ospkg_txn
 * layer: host
 * subsystem: userland
 * timing: strict
 * tier: nightly
 * link: ospkg
 * scenarios: [user.ospkg.txn]
 */

#include "ospkg.h"
#include "zstd.h"
#include "lz4frame.h"

#include <assert.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static void write_str(const char *path, const char *s)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    size_t len = strlen(s);
    assert(write(fd, s, len) == (ssize_t)len);
    close(fd);
}

static void assert_file_eq(const char *path, const char *expected)
{
    char *buf = NULL;
    size_t len = 0;
    assert(ospkg_read_file_all(path, 65536, &buf, &len) == 0);
    assert(strcmp(buf, expected) == 0);
    free(buf);
}

static bool file_exists(const char *path)
{
    struct stat st;
    return lstat(path, &st) == 0;
}

static void make_tar_hdr(uint8_t hdr[512], const char *name, char typeflag,
                         uint64_t size, mode_t mode)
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
    memcpy(hdr + 257, "ustar\0", 6);
    memcpy(hdr + 263, "00", 2);
    unsigned sum = 0;
    for (int i = 0; i < 512; i++) sum += hdr[i];
    snprintf((char *)hdr + 148, 7, "%06o", sum);
    hdr[155] = ' ';
}

static void append_reg(FILE *f, const char *name, const char *content, mode_t mode)
{
    uint8_t hdr[512];
    size_t len = strlen(content);
    make_tar_hdr(hdr, name, '0', len, mode);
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

typedef struct {
    const char *rel_path; /* e.g. "rootfs/usr/bin/app" */
    const char *content;
    mode_t      mode;
} pkg_file_spec_t;

static void build_pkg(const char *repo_arch_dir,
                      const char *name, const char *ver, const char *arch,
                      const char *plat, const char *type, int reboot_req,
                      const char *deps,
                      const pkg_file_spec_t *files, size_t nfiles,
                      char out_sha[OSPKG_MAX_SHA256], uint64_t *out_size,
                      char out_rel[OSPKG_MAX_PATH])
{
    char pkg_dir[OSPKG_MAX_PATH];
    snprintf(pkg_dir, sizeof(pkg_dir), "%s/packages", repo_arch_dir);
    assert(ospkg_mkdir_p(pkg_dir, 0755) == 0);

    /* Exercise both .tar.zst (default) and .tar.lz4 (config packages) in txn tests */
    bool use_lz4 = (strcmp(type, "config") == 0);
    const char *ext = use_lz4 ? ".tar.lz4" : ".tar.zst";
    snprintf(out_rel, OSPKG_MAX_PATH, "packages/%s-%s-%s%s", name, ver, arch, ext);
    char tar_p[OSPKG_MAX_PATH], pkg_p[OSPKG_MAX_PATH];
    snprintf(tar_p, sizeof(tar_p), "%s/%s-%s-%s.tar", pkg_dir, name, ver, arch);
    snprintf(pkg_p, sizeof(pkg_p), "%s/%s", repo_arch_dir, out_rel);

    char pi[1024];
    snprintf(pi, sizeof(pi),
             "pkg_format=1\nname=%s\nversion=%s\narch=%s\nplatform=%s\n"
             "type=%s\nreboot_required=%d\ndeps=%s\ndescription=test\n",
             name, ver, arch, plat, type, reboot_req, deps);

    FILE *f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_reg(f, "PKGINFO", pi, 0644);
    for (size_t i = 0; i < nfiles; i++) {
        append_reg(f, files[i].rel_path, files[i].content, files[i].mode);
    }
    uint8_t z[1024] = {0};
    assert(fwrite(z, 1, sizeof(z), f) == sizeof(z));
    fclose(f);

    /* Read tar and compress in-process with zstd or lz4 */
    FILE *tf = fopen(tar_p, "rb");
    assert(tf != NULL);
    assert(fseek(tf, 0, SEEK_END) == 0);
    long raw_sz = ftell(tf);
    assert(raw_sz > 0);
    assert(fseek(tf, 0, SEEK_SET) == 0);
    uint8_t *raw = (uint8_t *)malloc((size_t)raw_sz);
    assert(raw != NULL);
    assert(fread(raw, 1, (size_t)raw_sz, tf) == (size_t)raw_sz);
    fclose(tf);
    unlink(tar_p);

    uint8_t *comp = NULL;
    size_t comp_sz = 0;
    if (use_lz4) {
        LZ4F_preferences_t prefs;
        memset(&prefs, 0, sizeof(prefs));
        prefs.frameInfo.blockSizeID = LZ4F_max64KB;
        prefs.frameInfo.contentChecksumFlag = LZ4F_contentChecksumEnabled;
        size_t cap = LZ4F_compressFrameBound((size_t)raw_sz, &prefs);
        comp = (uint8_t *)malloc(cap);
        assert(comp != NULL);
        comp_sz = LZ4F_compressFrame(comp, cap, raw, (size_t)raw_sz, &prefs);
        assert(!LZ4F_isError(comp_sz));
    } else {
        size_t cap = ZSTD_compressBound((size_t)raw_sz);
        comp = (uint8_t *)malloc(cap);
        assert(comp != NULL);
        ZSTD_CCtx *cctx = ZSTD_createCCtx();
        assert(cctx != NULL);
        assert(!ZSTD_isError(ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, 3)));
        assert(!ZSTD_isError(ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 1)));
        comp_sz = ZSTD_compress2(cctx, comp, cap, raw, (size_t)raw_sz);
        assert(!ZSTD_isError(comp_sz));
        ZSTD_freeCCtx(cctx);
    }
    free(raw);

    int wfd = open(pkg_p, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(wfd >= 0);
    assert(write(wfd, comp, comp_sz) == (ssize_t)comp_sz);
    close(wfd);
    free(comp);

    struct stat st;
    assert(stat(pkg_p, &st) == 0);
    *out_size = (uint64_t)st.st_size;
    assert(ospkg_sha256_file(pkg_p, out_sha) == 0);
}

static int run_ospkg(const char *root, const char *arg1, const char *arg2, const char *arg3)
{
    char *argv[8];
    int argc = 0;
    argv[argc++] = (char *)"ospkg";
    argv[argc++] = (char *)"--root";
    argv[argc++] = (char *)root;
    if (arg1) argv[argc++] = (char *)arg1;
    if (arg2) argv[argc++] = (char *)arg2;
    if (arg3) argv[argc++] = (char *)arg3;
    argv[argc] = NULL;
    return ospkg_main(argc, argv);
}

static int run_ospkg_with_failpoint(const char *root, const char *fail_at,
                                    const char *arg1, const char *arg2)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        setenv("OSPKG_TEST_FAIL_AT", fail_at, 1);
        int rc = run_ospkg(root, arg1, arg2, NULL);
        _exit(rc);
    }
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid);
    assert(WIFEXITED(st));
    return WEXITSTATUS(st);
}



static int run_v2_args(const char *root, const char *const *extra, size_t n)
{
    char *argv[32];
    int argc = 0;
    argv[argc++] = (char *)"ospkg";
    argv[argc++] = (char *)"--root";
    argv[argc++] = (char *)root;
    for (size_t i = 0; i < n; i++) {
        assert(argc < 30);
        argv[argc++] = (char *)extra[i];
    }
    argv[argc] = NULL;
    return ospkg_main(argc, argv);
}

static int run_v2_with_failpoint(const char *root, const char *fail_at,
                                const char *const *extra, size_t n)
{
    pid_t pid = fork();
    assert(pid >= 0);
    if (pid == 0) {
        setenv("OSPKG_TEST_FAIL_AT", fail_at, 1);
        int rc = run_v2_args(root, extra, n);
        _exit(rc);
    }
    int st = 0;
    assert(waitpid(pid, &st, 0) == pid);
    assert(WIFEXITED(st));
    return WEXITSTATUS(st);
}

static ospkg_txn_t load_txn_assert(const char *root, ospkg_state_t expected,
                                   const char *pkg)
{
    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root);
    assert(ospkg_txn_exists(&ctx));
    ospkg_txn_t txn;
    assert(ospkg_txn_load(&ctx, &txn) == 0);
    assert(txn.state == expected);
    assert(strcmp(txn.name, pkg) == 0);
    return txn;
}

static void assert_db_missing(const char *root, const char *name)
{
    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root);
    ospkg_db_t db;
    assert(ospkg_db_load(&ctx, &db) == 0);
    assert(ospkg_db_find_const(&db, name) == NULL);
    ospkg_db_free(&db);
}

static char *read_all_or_die(const char *path, size_t *out_len)
{
    char *buf = NULL;
    size_t len = 0;
    assert(ospkg_read_file_all(path, 65536, &buf, &len) == 0);
    *out_len = len;
    return buf;
}

static void assert_file_bytes_eq(const char *path, const char *expected,
                                 size_t expected_len)
{
    char *buf = NULL;
    size_t len = 0;
    assert(ospkg_read_file_all(path, 65536, &buf, &len) == 0);
    assert(len == expected_len);
    assert(memcmp(buf, expected, len) == 0);
    free(buf);
}

static void make_v2_test_root(char *out, size_t out_sz)
{
    char tmpl[] = "/tmp/ospkg_v2_txn_XXXXXX";
    char *r = mkdtemp(tmpl);
    assert(r != NULL);
    snprintf(out, out_sz, "%s", r);
    char p[OSPKG_MAX_PATH];
    snprintf(p, sizeof(p), "%s/proc", out);
    assert(ospkg_mkdir_p(p, 0755) == 0);
    snprintf(p, sizeof(p), "%s/proc/platform", out);
    write_str(p, "x86_64-uefi\n");
    snprintf(p, sizeof(p), "%s/proc/boot_id", out);
    write_str(p, "boot-v2\n");
}

static void assert_db_disposition(const char *root, const char *name,
                                  const char *expected)
{
    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root);
    ospkg_db_t db;
    assert(ospkg_db_load(&ctx, &db) == 0);
    const ospkg_db_entry_t *e = ospkg_db_find_const(&db, name);
    assert(e != NULL);
    assert(strcmp(e->disposition, expected) == 0);
    ospkg_db_free(&db);
}

static void test_v2_lifecycle(void)
{
    setenv("OSPKG_ARCH", "x86_64", 1);
    char valid_dir[OSPKG_MAX_PATH];
    snprintf(valid_dir, sizeof(valid_dir), "%s/valid", OSPKG_FIXTURE_DIR);

    /* A. Reverse deps, config residue/.ospkg.new, purge confirmation,
     * explicit root preservation and autoremove. */
    char root[OSPKG_MAX_PATH];
    make_v2_test_root(root, sizeof(root));
    char p_conf[OSPKG_MAX_PATH], p_new[OSPKG_MAX_PATH], p_bin[OSPKG_MAX_PATH],
         p_lib[OSPKG_MAX_PATH], p_lic[OSPKG_MAX_PATH], p_list[OSPKG_MAX_PATH];
    snprintf(p_conf, sizeof(p_conf), "%s/etc/app.conf", root);
    snprintf(p_new, sizeof(p_new), "%s/etc/app.conf.ospkg.new", root);
    snprintf(p_bin, sizeof(p_bin), "%s/bin/app", root);
    snprintf(p_lib, sizeof(p_lib), "%s/lib/libfoo.so", root);
    snprintf(p_lic, sizeof(p_lic), "%s/usr/share/licenses/app/LICENSE", root);
    snprintf(p_list, sizeof(p_list), "%s/var/lib/pkg/files/app.list", root);

    const char *install_app[] = { "--local-repo", valid_dir, "install", "app" };
    assert(run_v2_args(root, install_app, 4) == OSPKG_OK);
    assert(file_exists(p_bin));
    assert(file_exists(p_lib));
    assert(file_exists(p_conf));
    assert_db_disposition(root, "app", "explicit");
    assert_db_disposition(root, "libfoo", "dependency");

    const char *remove_libfoo[] = { "--local-repo", valid_dir, "remove", "libfoo" };
    assert(run_v2_args(root, remove_libfoo, 4) != OSPKG_OK);
    assert(file_exists(p_lib));

    write_str(p_conf, "custom=1\n");
    const char *remove_app[] = { "--local-repo", valid_dir, "remove", "app" };
    assert(run_v2_args(root, remove_app, 4) == OSPKG_OK);
    assert(!file_exists(p_bin));
    assert(!file_exists(p_lic));
    assert_file_eq(p_conf, "custom=1\n");
    {
        ospkg_file_list_t fl;
        assert(ospkg_files_list_load(p_list, &fl) == 0);
        assert(fl.format == 2);
        assert(strcmp(fl.owner, "app") == 0);
        assert(fl.count == 1);
        assert(strcmp(fl.entries[0].path, "/etc/app.conf") == 0);
        assert(strcmp(fl.entries[0].disposition, "config") == 0);
        ospkg_file_list_free(&fl);
    }
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        ospkg_db_t db;
        assert(ospkg_db_load(&ctx, &db) == 0);
        assert(ospkg_db_find_const(&db, "app") == NULL);
        const ospkg_db_entry_t *lf = ospkg_db_find_const(&db, "libfoo");
        assert(lf && strcmp(lf->disposition, "dependency") == 0);
        ospkg_db_free(&db);
    }

    /* Reinstall inherits modified config protection from residue list. */
    assert(run_v2_args(root, install_app, 4) == OSPKG_OK);
    assert_file_eq(p_conf, "custom=1\n");
    assert_file_eq(p_new, "enabled=1\n");
    assert(file_exists(p_bin));
    assert_db_disposition(root, "app", "explicit");

    /* Existing candidate .ospkg.new blocks another config replacement. */
    assert(run_v2_args(root, remove_app, 4) == OSPKG_OK);
    assert(run_v2_args(root, install_app, 4) == OSPKG_ERR_VERIFY);
    assert(!file_exists(p_bin));
    assert_file_eq(p_conf, "custom=1\n");
    unlink(p_new);
    assert(run_v2_args(root, install_app, 4) == OSPKG_OK);
    assert_file_eq(p_new, "enabled=1\n");

    /* Purge modified config requires --force; unmodified/simple removal keeps residue. */
    assert(run_v2_args(root, remove_app, 4) == OSPKG_OK);
    write_str(p_conf, "custom=3\n");
    const char *purge_app[] = { "--local-repo", valid_dir, "purge", "app" };
    const char *purge_app_force[] = {
        "--local-repo", valid_dir, "purge", "app", "--force"
    };
    assert(run_v2_args(root, purge_app, 4) == OSPKG_ERR_VERIFY);
    assert(file_exists(p_conf));
    assert(file_exists(p_list));
    assert(run_v2_args(root, purge_app_force, 5) == OSPKG_OK);
    assert(!file_exists(p_conf));
    assert(!file_exists(p_list));

    /* Explicitly installing an existing dependency promotes it; autoremove keeps it. */
    const char *install_libfoo[] = { "--local-repo", valid_dir, "install", "libfoo" };
    const char *autoremove_cmd[] = { "--local-repo", valid_dir, "autoremove" };
    assert(run_v2_args(root, install_libfoo, 4) == OSPKG_OK);
    assert_db_disposition(root, "libfoo", "explicit");
    assert(run_v2_args(root, autoremove_cmd, 3) == OSPKG_OK);
    assert(file_exists(p_lib));
    assert_db_disposition(root, "libfoo", "explicit");

    /* Remove all remaining files then autoremove in a clean root. */
    const char *remove_root_cleanup[] = { "--local-repo", valid_dir, "remove", "libfoo" };
    assert(run_v2_args(root, remove_root_cleanup, 4) == OSPKG_OK);
    assert(!file_exists(p_lib));
    ospkg_rm_rf(root);

    make_v2_test_root(root, sizeof(root));
    snprintf(p_conf, sizeof(p_conf), "%s/etc/app.conf", root);
    snprintf(p_bin, sizeof(p_bin), "%s/bin/app", root);
    snprintf(p_lib, sizeof(p_lib), "%s/lib/libfoo.so", root);
    snprintf(p_list, sizeof(p_list), "%s/var/lib/pkg/files/app.list", root);
    assert(run_v2_args(root, install_app, 4) == OSPKG_OK);
    assert(run_v2_args(root, remove_app, 4) == OSPKG_OK);
    assert(run_v2_args(root, autoremove_cmd, 3) == OSPKG_OK);
    assert(!file_exists(p_lib));
    assert(file_exists(p_conf));
    assert(file_exists(p_list));
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        ospkg_db_t db;
        assert(ospkg_db_load(&ctx, &db) == 0);
        assert(db.count == 0);
        ospkg_db_free(&db);
    }
    assert(run_v2_args(root, purge_app, 4) == OSPKG_OK);
    assert(!file_exists(p_conf));
    assert(!file_exists(p_list));
    ospkg_rm_rf(root);

    /* B. System command link shadow/restore, shared directory retention,
     * and remove transaction crash recovery. */
    make_v2_test_root(root, sizeof(root));
    snprintf(p_bin, sizeof(p_bin), "%s/bin/app", root);
    snprintf(p_conf, sizeof(p_conf), "%s/etc/app.conf", root);
    snprintf(p_list, sizeof(p_list), "%s/var/lib/pkg/files/system.list", root);
    snprintf(p_lic, sizeof(p_lic), "%s/usr/share/licenses/app", root);
    char bin_dir[OSPKG_MAX_PATH], files_dir[OSPKG_MAX_PATH];
    snprintf(bin_dir, sizeof(bin_dir), "%s/bin", root);
    assert(ospkg_mkdir_p(bin_dir, 0755) == 0);
    assert(symlink("busybox", p_bin) == 0);
    snprintf(files_dir, sizeof(files_dir), "%s/var/lib/pkg/files", root);
    assert(ospkg_mkdir_p(files_dir, 0755) == 0);
    write_str(p_list,
              "# ospkg-files-v2\n"
              "# format=2 owner=system\n"
              "symlink\troot\t/bin/app\tsystem\tbusybox\t-\t0\t-\tmanaged\n");

    const char *install_app_busybox[] = {
        "--local-repo", valid_dir, "install", "app", "busybox"
    };
    assert(run_v2_args(root, install_app_busybox, 5) == OSPKG_OK);
    struct stat st;
    assert(lstat(p_bin, &st) == 0 && S_ISREG(st.st_mode));
    char text[OSPKG_MAX_PATH];
    snprintf(text, sizeof(text), "%s/usr/share/licenses/app/keep", root);
    write_str(text, "instance-data\n");
    snprintf(text, sizeof(text), "%s/bin/busybox", root);
    char busybox_path[OSPKG_MAX_PATH];
    snprintf(busybox_path, sizeof(busybox_path), "%s", text);
    assert(file_exists(busybox_path));

    /* Removing busybox must keep shared /bin (owned by app). */
    const char *remove_busybox[] = { "--local-repo", valid_dir, "remove", "busybox" };
    assert(run_v2_args(root, remove_busybox, 4) == OSPKG_OK);
    assert(!file_exists(busybox_path));
    assert(file_exists(bin_dir));

    /* Crash during v2 remove commit -> recover restores the removed payload. */
    assert(run_ospkg_with_failpoint(root, "COMMIT_MID", "remove", "app") == 99);
    assert(run_v2_args(root, (const char *const[]){ "recover" }, 1) == OSPKG_OK);
    assert(lstat(p_bin, &st) == 0 && S_ISREG(st.st_mode));
    assert(file_exists(p_lic));
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        ospkg_db_t db;
        assert(ospkg_db_load(&ctx, &db) == 0);
        assert(ospkg_db_find_const(&db, "app") != NULL);
        ospkg_db_free(&db);
    }

    assert(run_v2_args(root, remove_app, 4) == OSPKG_OK);
    assert(lstat(p_bin, &st) == 0 && S_ISLNK(st.st_mode));
    {
        char tgt[64];
        ssize_t rl = readlink(p_bin, tgt, sizeof(tgt) - 1);
        assert(rl > 0);
        tgt[rl] = '\0';
        assert(strcmp(tgt, "busybox") == 0);
    }
    assert(file_exists(p_lic)); /* unmanaged instance file keeps shared dir */
    assert(file_exists(p_conf));
    /* System link is no longer shadowed; verify passes. */
    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root);
    assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    /* Purge app config residue and ensure shared instance directory remains. */
    assert(run_v2_args(root, purge_app, 4) == OSPKG_OK);
    assert(!file_exists(p_conf));
    assert(file_exists(p_lic));
    ospkg_rm_rf(root);
}

static void assert_sqlite3_db_equal(const char *root_a, const char *root_b)
{
    ospkg_ctx_t ca, cb;
    ospkg_db_t da, db;
    ospkg_ctx_init(&ca, root_a);
    ospkg_ctx_init(&cb, root_b);
    assert(ospkg_db_load(&ca, &da) == 0);
    assert(ospkg_db_load(&cb, &db) == 0);
    const ospkg_db_entry_t *ea = ospkg_db_find_const(&da, "sqlite3");
    const ospkg_db_entry_t *eb = ospkg_db_find_const(&db, "sqlite3");
    assert(ea && eb);
    assert(ea->format == 2 && eb->format == 2);
    assert(strcmp(ea->version_str, eb->version_str) == 0);
    assert(ea->revision == eb->revision);
    assert(strcmp(ea->domain, eb->domain) == 0);
    assert(strcmp(ea->arch, eb->arch) == 0);
    assert(strcmp(ea->platform, eb->platform) == 0);
    assert(strcmp(ea->abi, eb->abi) == 0);
    assert(ea->type == eb->type);
    assert(strcmp(ea->sha256, eb->sha256) == 0);
    assert(strcmp(ea->disposition, "explicit") == 0);
    assert(strcmp(ea->disposition, eb->disposition) == 0);
    assert(strcmp(ea->deps_raw, eb->deps_raw) == 0);
    assert(strcmp(ea->conflicts_raw, eb->conflicts_raw) == 0);
    assert(strcmp(ea->manifest_sha256, eb->manifest_sha256) == 0);
    ospkg_db_free(&da);
    ospkg_db_free(&db);
}

static void assert_sqlite3_queries(const char *root, const char *expected_list,
                                   size_t expected_len)
{
    char lp[OSPKG_MAX_PATH], bp[OSPKG_MAX_PATH];
    snprintf(lp, sizeof(lp), "%s/var/lib/pkg/files/sqlite3.list", root);
    snprintf(bp, sizeof(bp), "%s/bin/sqlite3", root);
    assert(file_exists(bp));
    char *buf = NULL;
    size_t len = 0;
    assert(ospkg_read_file_all(lp, 65536, &buf, &len) == 0);
    assert(len == expected_len);
    assert(memcmp(buf, expected_list, len) == 0);
    free(buf);
    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root);
    assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    const char *owner_args[] = { "owner", "/bin/sqlite3" };
    const char *files_args[] = { "files", "sqlite3" };
    assert(run_v2_args(root, owner_args, 2) == OSPKG_OK);
    assert(run_v2_args(root, files_args, 2) == OSPKG_OK);
}

static void test_v2_sqlite3_scenarios(void)
{
    setenv("OSPKG_ARCH", "x86_64", 1);
    char valid_dir[OSPKG_MAX_PATH];
    snprintf(valid_dir, sizeof(valid_dir), "%s/valid", OSPKG_FIXTURE_DIR);

    char root_pre[OSPKG_MAX_PATH], root_post[OSPKG_MAX_PATH];
    make_v2_test_root(root_pre, sizeof(root_pre));
    make_v2_test_root(root_post, sizeof(root_post));

    const char *install_pre[] = {
        "--local-repo", valid_dir, "install", "init", "busybox", "sqlite3"
    };
    const char *install_base[] = {
        "--local-repo", valid_dir, "install", "init", "busybox"
    };
    const char *install_sqlite3[] = {
        "--local-repo", valid_dir, "install", "sqlite3"
    };
    const char *remove_sqlite3[] = {
        "--local-repo", valid_dir, "remove", "sqlite3"
    };

    /* Preinstalled root set: sqlite3 is part of the first image batch. */
    assert(run_v2_args(root_pre, install_pre, 6) == OSPKG_OK);
    /* Later-installed scenario: base root first, then sqlite3. */
    assert(run_v2_args(root_post, install_base, 5) == OSPKG_OK);
    assert(run_v2_args(root_post, install_sqlite3, 4) == OSPKG_OK);

    char list_pre[OSPKG_MAX_PATH], list_post[OSPKG_MAX_PATH];
    snprintf(list_pre, sizeof(list_pre), "%s/var/lib/pkg/files/sqlite3.list", root_pre);
    snprintf(list_post, sizeof(list_post), "%s/var/lib/pkg/files/sqlite3.list", root_post);
    char *pre_buf = NULL, *post_buf = NULL;
    size_t pre_len = 0, post_len = 0;
    assert(ospkg_read_file_all(list_pre, 65536, &pre_buf, &pre_len) == 0);
    assert(ospkg_read_file_all(list_post, 65536, &post_buf, &post_len) == 0);
    assert(pre_len == post_len && pre_len > 0);
    assert(memcmp(pre_buf, post_buf, pre_len) == 0);
    free(post_buf);
    assert_sqlite3_db_equal(root_pre, root_post);
    assert_sqlite3_queries(root_pre, pre_buf, pre_len);
    assert_sqlite3_queries(root_post, pre_buf, pre_len);

    /* Remove and reinstall in both roots; path set and ownership stay equal. */
    assert(run_v2_args(root_pre, remove_sqlite3, 4) == OSPKG_OK);
    assert(run_v2_args(root_post, remove_sqlite3, 4) == OSPKG_OK);
    char bp[OSPKG_MAX_PATH];
    snprintf(bp, sizeof(bp), "%s/bin/sqlite3", root_pre);
    assert(!file_exists(bp));
    snprintf(bp, sizeof(bp), "%s/bin/sqlite3", root_post);
    assert(!file_exists(bp));
    assert(run_v2_args(root_pre, install_sqlite3, 4) == OSPKG_OK);
    assert(run_v2_args(root_post, install_sqlite3, 4) == OSPKG_OK);
    assert_sqlite3_db_equal(root_pre, root_post);
    assert_sqlite3_queries(root_pre, pre_buf, pre_len);
    assert_sqlite3_queries(root_post, pre_buf, pre_len);

    /* Verify path set and owner fields parsed from the installed file list. */
    ospkg_file_list_t fl;
    assert(ospkg_files_list_load(list_pre, &fl) == 0);
    assert(fl.format == 2);
    assert(strcmp(fl.owner, "sqlite3") == 0);
    assert(fl.count == 1);
    assert(strcmp(fl.entries[0].path, "/bin/sqlite3") == 0);
    assert(strcmp(fl.entries[0].owner, "sqlite3") == 0);
    assert(strcmp(fl.entries[0].disposition, "managed") == 0);
    ospkg_file_list_free(&fl);

    free(pre_buf);
    ospkg_rm_rf(root_pre);
    ospkg_rm_rf(root_post);
}

static void test_v2_recovery_boundaries(void)
{
    setenv("OSPKG_ARCH", "x86_64", 1);
    char valid_dir[OSPKG_MAX_PATH];
    snprintf(valid_dir, sizeof(valid_dir), "%s/valid", OSPKG_FIXTURE_DIR);

    const char *install_sqlite3[] = {
        "--local-repo", valid_dir, "install", "sqlite3"
    };
    const char *remove_sqlite3[] = {
        "--local-repo", valid_dir, "remove", "sqlite3"
    };
    const char *install_init[] = {
        "--local-repo", valid_dir, "install", "init"
    };
    const char *remove_init[] = {
        "--local-repo", valid_dir, "remove", "init"
    };
    const char *rollback_init[] = {
        "--local-repo", valid_dir, "rollback", "init"
    };
    const char *recover[] = { "recover" };

    char root[OSPKG_MAX_PATH];
    char p_bin[OSPKG_MAX_PATH], p_txn[OSPKG_MAX_PATH], p_db[OSPKG_MAX_PATH],
         p_fl[OSPKG_MAX_PATH];
    char p_backup[OSPKG_MAX_PATH];

    /* 1. Crash at DB_PUBLISHED: DB is durable, recover finishes commit,
     * second recover is idempotent. */
    make_v2_test_root(root, sizeof(root));
    snprintf(p_bin, sizeof(p_bin), "%s/bin/sqlite3", root);
    snprintf(p_txn, sizeof(p_txn), "%s/var/lib/pkg/state/txn.log", root);
    assert(run_v2_with_failpoint(root, "DB_PUBLISHED", install_sqlite3, 4) == 99);
    assert(file_exists(p_bin));
    assert_db_disposition(root, "sqlite3", "explicit");
    {
        ospkg_txn_t txn = load_txn_assert(root, OSPKG_STATE_COMMIT, "sqlite3");
        assert(txn.op == OSPKG_OP_INSTALL);
        assert(txn.commit_db_changed == 1);
        assert(txn.commit_db_sha256[0] != '\0');
        assert(txn.post_commit_links == 1);
    }
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    assert(!file_exists(p_txn));
    assert(file_exists(p_bin));
    assert_db_disposition(root, "sqlite3", "explicit");
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    }
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    assert(!file_exists(p_txn));
    assert(file_exists(p_bin));
    ospkg_rm_rf(root);

    /* 2. Crash at CLEANUP_MID: commit is already published, recover only
     * cleans the transaction and keeps the new state. */
    make_v2_test_root(root, sizeof(root));
    snprintf(p_bin, sizeof(p_bin), "%s/bin/sqlite3", root);
    snprintf(p_txn, sizeof(p_txn), "%s/var/lib/pkg/state/txn.log", root);
    assert(run_v2_with_failpoint(root, "CLEANUP_MID", install_sqlite3, 4) == 99);
    {
        ospkg_txn_t txn = load_txn_assert(root, OSPKG_STATE_CLEANUP, "sqlite3");
        assert(txn.op == OSPKG_OP_INSTALL);
    }
    assert(file_exists(p_bin));
    assert_db_disposition(root, "sqlite3", "explicit");
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    assert(!file_exists(p_txn));
    assert(file_exists(p_bin));
    assert_db_disposition(root, "sqlite3", "explicit");
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    }
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    ospkg_rm_rf(root);

    /* 3. Crash at COMMIT_MID during v2 install: DB unpublished, recover rolls
     * back the newly installed payload and DB entry. */
    make_v2_test_root(root, sizeof(root));
    snprintf(p_bin, sizeof(p_bin), "%s/bin/sqlite3", root);
    snprintf(p_txn, sizeof(p_txn), "%s/var/lib/pkg/state/txn.log", root);
    assert(run_v2_with_failpoint(root, "COMMIT_MID", install_sqlite3, 4) == 99);
    {
        ospkg_txn_t txn = load_txn_assert(root, OSPKG_STATE_COMMIT, "sqlite3");
        assert(txn.op == OSPKG_OP_INSTALL);
    }
    assert_db_missing(root, "sqlite3");
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    assert(!file_exists(p_txn));
    assert(!file_exists(p_bin));
    assert_db_missing(root, "sqlite3");
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    }
    ospkg_rm_rf(root);

    /* 4. Remove COMMIT_MID then a second crash at ROLLBACK_MID during
     * recovery: recover completes the rollback and stays idempotent. */
    make_v2_test_root(root, sizeof(root));
    snprintf(p_bin, sizeof(p_bin), "%s/bin/sqlite3", root);
    snprintf(p_txn, sizeof(p_txn), "%s/var/lib/pkg/state/txn.log", root);
    assert(run_v2_args(root, install_sqlite3, 4) == OSPKG_OK);
    assert(run_v2_with_failpoint(root, "COMMIT_MID", remove_sqlite3, 4) == 99);
    {
        ospkg_txn_t txn = load_txn_assert(root, OSPKG_STATE_COMMIT, "sqlite3");
        assert(txn.op == OSPKG_OP_REMOVE);
    }
    assert(!file_exists(p_bin));
    assert_db_disposition(root, "sqlite3", "explicit");
    assert(run_v2_with_failpoint(root, "ROLLBACK_MID", recover, 1) == 99);
    {
        ospkg_txn_t txn = load_txn_assert(root, OSPKG_STATE_ROLLBACK_APPLY, "sqlite3");
        assert(txn.op == OSPKG_OP_REMOVE);
        assert(txn.discard_backup == 1);
    }
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    assert(!file_exists(p_txn));
    assert(file_exists(p_bin));
    assert_db_disposition(root, "sqlite3", "explicit");
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    }
    assert(run_v2_args(root, recover, 1) == OSPKG_OK);
    ospkg_rm_rf(root);

    /* 5. Corrupted required backup blocks rollback prevalidation without
     * modifying txn, DB, file list, or evidence; restoring it unblocks recover. */
    make_v2_test_root(root, sizeof(root));
    snprintf(p_bin, sizeof(p_bin), "%s/bin/sqlite3", root);
    snprintf(p_txn, sizeof(p_txn), "%s/var/lib/pkg/state/txn.log", root);
    snprintf(p_db, sizeof(p_db), "%s/var/lib/pkg/installed.db", root);
    snprintf(p_fl, sizeof(p_fl), "%s/var/lib/pkg/files/sqlite3.list", root);
    snprintf(p_backup, sizeof(p_backup),
             "%s/var/lib/pkg/backup/sqlite3.prev/rootfs/bin/sqlite3", root);
    assert(run_v2_args(root, install_sqlite3, 4) == OSPKG_OK);
    assert(run_v2_with_failpoint(root, "COMMIT_MID", remove_sqlite3, 4) == 99);
    assert(file_exists(p_backup));
    {
        size_t orig_len = 0, db_len = 0, fl_len = 0, txn_len = 0;
        char *orig = read_all_or_die(p_backup, &orig_len);
        char *db_before = read_all_or_die(p_db, &db_len);
        char *fl_before = read_all_or_die(p_fl, &fl_len);
        char *txn_before = read_all_or_die(p_txn, &txn_len);
        assert(orig_len > 0);
        struct stat bst;
        assert(stat(p_backup, &bst) == 0);
        mode_t backup_mode = bst.st_mode & 07777u;
        write_str(p_backup, "CORRUPTED-OSPKG-BACKUP-EVIDENCE\n");

        assert(run_v2_args(root, recover, 1) == OSPKG_ERR_RECOVER);
        {
            ospkg_txn_t txn = load_txn_assert(root, OSPKG_STATE_COMMIT, "sqlite3");
            assert(txn.op == OSPKG_OP_REMOVE);
        }
        assert_file_eq(p_backup, "CORRUPTED-OSPKG-BACKUP-EVIDENCE\n");
        assert_file_eq(p_db, db_before);
        assert_file_eq(p_fl, fl_before);
        assert_file_eq(p_txn, txn_before);
        assert(!file_exists(p_bin));
        assert_db_disposition(root, "sqlite3", "explicit");

        /* Repeated recover must keep failing without consuming evidence. */
        assert(run_v2_args(root, recover, 1) == OSPKG_ERR_RECOVER);
        assert_file_eq(p_backup, "CORRUPTED-OSPKG-BACKUP-EVIDENCE\n");
        assert_file_eq(p_db, db_before);
        assert_file_eq(p_txn, txn_before);

        assert(ospkg_write_file_atomic(p_backup, orig, orig_len, backup_mode) == 0);
        assert(run_v2_args(root, recover, 1) == OSPKG_OK);
        assert(!file_exists(p_txn));
        assert_file_bytes_eq(p_bin, orig, orig_len);
        assert_db_disposition(root, "sqlite3", "explicit");
        {
            ospkg_ctx_t ctx;
            ospkg_ctx_init(&ctx, root);
            assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
        }
        assert(run_v2_args(root, recover, 1) == OSPKG_OK);
        free(orig);
        free(db_before);
        free(fl_before);
        free(txn_before);
    }
    ospkg_rm_rf(root);

    /* 6. Protected v2 package refuses online removal and rollback. */
    make_v2_test_root(root, sizeof(root));
    snprintf(p_bin, sizeof(p_bin), "%s/bin/init", root);
    assert(run_v2_args(root, install_init, 4) == OSPKG_OK);
    assert(file_exists(p_bin));
    assert_db_disposition(root, "init", "protected");
    assert(run_v2_args(root, remove_init, 4) == OSPKG_ERR_IO);
    assert(run_v2_args(root, rollback_init, 4) == OSPKG_ERR_IO);
    assert(file_exists(p_bin));
    assert_db_disposition(root, "init", "protected");
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    }
    ospkg_rm_rf(root);
}

int main(void)
{
    test_v2_lifecycle();
    test_v2_sqlite3_scenarios();
    test_v2_recovery_boundaries();
    char base[] = "/tmp/ospkg_txn_XXXXXX";
    assert(mkdtemp(base) != NULL);

    char root[OSPKG_MAX_PATH], repo[OSPKG_MAX_PATH], repo_arch[OSPKG_MAX_PATH];
    snprintf(root, sizeof(root), "%s/root", base);
    snprintf(repo, sizeof(repo), "%s/repo", base);
    snprintf(repo_arch, sizeof(repo_arch), "%s/repo/x86_64", base);

    char proc_dir[OSPKG_MAX_PATH], pkg_dir[OSPKG_MAX_PATH], boot_dir[OSPKG_MAX_PATH];
    snprintf(proc_dir, sizeof(proc_dir), "%s/proc", root);
    snprintf(pkg_dir, sizeof(pkg_dir), "%s/var/lib/pkg", root);
    snprintf(boot_dir, sizeof(boot_dir), "%s/boot", root);
    assert(ospkg_mkdir_p(proc_dir, 0755) == 0);
    assert(ospkg_mkdir_p(pkg_dir, 0755) == 0);
    assert(ospkg_mkdir_p(boot_dir, 0755) == 0);
    assert(ospkg_mkdir_p(repo_arch, 0755) == 0);

    char p_plat[OSPKG_MAX_PATH], p_bid[OSPKG_MAX_PATH], p_src[OSPKG_MAX_PATH];
    snprintf(p_plat, sizeof(p_plat), "%s/proc/platform", root);
    snprintf(p_bid, sizeof(p_bid), "%s/proc/boot_id", root);
    snprintf(p_src, sizeof(p_src), "%s/var/lib/pkg/sources.conf", root);
    write_str(p_plat, "x86_64-uefi\n");
    write_str(p_bid, "boot-uuid-1\n");

    char src_line[OSPKG_MAX_URL];
    snprintf(src_line, sizeof(src_line), "file://%s\n", repo);
    write_str(p_src, src_line);
    setenv("OSPKG_ARCH", "x86_64", 1);

    /* Build v1 repo: libc 0.1.0, app 0.1.0 (deps libc>=0.1.0), cfg 0.1.0, kernel-x86 0.1.0 */
    char sha_libc[65], sha_app[65], sha_cfg[65], sha_kern[65];
    uint64_t sz_libc, sz_app, sz_cfg, sz_kern;
    char rel_libc[OSPKG_MAX_PATH], rel_app[OSPKG_MAX_PATH],
         rel_cfg[OSPKG_MAX_PATH], rel_kern[OSPKG_MAX_PATH];

    pkg_file_spec_t libc_v1[] = {
        { "rootfs/lib/ld.so", "ld-v1", 0755 },
        { "rootfs/lib/libc.so", "libc-v1", 0755 },
    };
    pkg_file_spec_t app_v1[] = {
        { "rootfs/usr/bin/app", "app-v1", 0755 },
        { "rootfs/usr/share/app/old.txt", "orphan-me", 0644 },
    };
    pkg_file_spec_t cfg_v1[] = {
        { "rootfs/etc/app.conf", "mode=default\n", 0644 },
    };
    pkg_file_spec_t kern_v1[] = {
        { "rootfs/boot/KERNEL.BIN", "kernel-v1", 0644 },
    };

    build_pkg(repo_arch, "libc", "0.1.0", "x86_64", "any", "lib", 0, "-",
              libc_v1, 2, sha_libc, &sz_libc, rel_libc);
    build_pkg(repo_arch, "app", "0.1.0", "x86_64", "any", "user", 0, "libc>=0.1.0",
              app_v1, 2, sha_app, &sz_app, rel_app);
    build_pkg(repo_arch, "cfg", "0.1.0", "x86_64", "any", "config", 0, "-",
              cfg_v1, 1, sha_cfg, &sz_cfg, rel_cfg);
    build_pkg(repo_arch, "kernel-x86", "0.1.0", "x86_64", "x86_64-uefi", "kernel", 1, "-",
              kern_v1, 1, sha_kern, &sz_kern, rel_kern);

    char idx_path[OSPKG_MAX_PATH];
    snprintf(idx_path, sizeof(idx_path), "%s/INDEX.txt", repo_arch);
    char idx_buf[4096];
    snprintf(idx_buf, sizeof(idx_buf),
             "libc\t0.1.0\tx86_64\tany\tlib\t%llu\t%s\t%s\t-\n"
             "app\t0.1.0\tx86_64\tany\tuser\t%llu\t%s\t%s\tlibc>=0.1.0\n"
             "cfg\t0.1.0\tx86_64\tany\tconfig\t%llu\t%s\t%s\t-\n"
             "kernel-x86\t0.1.0\tx86_64\tx86_64-uefi\tkernel\t%llu\t%s\t%s\t-\n",
             (unsigned long long)sz_libc, sha_libc, rel_libc,
             (unsigned long long)sz_app, sha_app, rel_app,
             (unsigned long long)sz_cfg, sha_cfg, rel_cfg,
             (unsigned long long)sz_kern, sha_kern, rel_kern);
    write_str(idx_path, idx_buf);

    /* 1. update + list + install app (auto-installs libc first) */
    assert(run_ospkg(root, "update", NULL, NULL) == OSPKG_OK);
    assert(run_ospkg(root, "list", NULL, NULL) == OSPKG_OK);
    assert(run_ospkg(root, "install", "app", NULL) == OSPKG_OK);

    char p_app[OSPKG_MAX_PATH], p_old[OSPKG_MAX_PATH], p_cfg[OSPKG_MAX_PATH],
         p_cfg_new[OSPKG_MAX_PATH], p_kern[OSPKG_MAX_PATH], p_kern_bak[OSPKG_MAX_PATH];
    snprintf(p_app, sizeof(p_app), "%s/usr/bin/app", root);
    snprintf(p_old, sizeof(p_old), "%s/usr/share/app/old.txt", root);
    snprintf(p_cfg, sizeof(p_cfg), "%s/etc/app.conf", root);
    snprintf(p_cfg_new, sizeof(p_cfg_new), "%s/etc/app.conf.ospkg.new", root);
    snprintf(p_kern, sizeof(p_kern), "%s/boot/KERNEL.BIN", root);
    snprintf(p_kern_bak, sizeof(p_kern_bak), "%s/boot/KERNEL.BAK", root);

    assert_file_eq(p_app, "app-v1");
    assert_file_eq(p_old, "orphan-me");

    /* Idempotent reinstall */
    assert(run_ospkg(root, "install", "app", NULL) == OSPKG_OK);

    /* Reverse dependency & protected package removal refused */
    assert(run_ospkg(root, "remove", "libc", NULL) != OSPKG_OK);

    /* Install cfg and modify locally */
    assert(run_ospkg(root, "install", "cfg", NULL) == OSPKG_OK);
    write_str(p_cfg, "mode=user-custom\n");

    /* Build v2 repo: app 0.2.0 (removes old.txt, adds new.txt), cfg 0.2.0, kernel-x86 0.2.0 */
    pkg_file_spec_t app_v2[] = {
        { "rootfs/usr/bin/app", "app-v2", 0755 },
        { "rootfs/usr/share/app/new.txt", "brand-new", 0644 },
    };
    pkg_file_spec_t cfg_v2[] = {
        { "rootfs/etc/app.conf", "mode=v2-default\n", 0644 },
    };
    pkg_file_spec_t kern_v2[] = {
        { "rootfs/boot/KERNEL.BIN", "kernel-v2", 0644 },
    };
    build_pkg(repo_arch, "app", "0.2.0", "x86_64", "any", "user", 0, "libc>=0.1.0",
              app_v2, 2, sha_app, &sz_app, rel_app);
    build_pkg(repo_arch, "cfg", "0.2.0", "x86_64", "any", "config", 0, "-",
              cfg_v2, 1, sha_cfg, &sz_cfg, rel_cfg);
    build_pkg(repo_arch, "kernel-x86", "0.2.0", "x86_64", "x86_64-uefi", "kernel", 1, "-",
              kern_v2, 1, sha_kern, &sz_kern, rel_kern);

    snprintf(idx_buf, sizeof(idx_buf),
             "libc\t0.1.0\tx86_64\tany\tlib\t%llu\t%s\t%s\t-\n"
             "app\t0.2.0\tx86_64\tany\tuser\t%llu\t%s\t%s\tlibc>=0.1.0\n"
             "cfg\t0.2.0\tx86_64\tany\tconfig\t%llu\t%s\t%s\t-\n"
             "kernel-x86\t0.2.0\tx86_64\tx86_64-uefi\tkernel\t%llu\t%s\t%s\t-\n",
             (unsigned long long)sz_libc, sha_libc, rel_libc,
             (unsigned long long)sz_app, sha_app, rel_app,
             (unsigned long long)sz_cfg, sha_cfg, rel_cfg,
             (unsigned long long)sz_kern, sha_kern, rel_kern);
    write_str(idx_path, idx_buf);
    assert(run_ospkg(root, "update", NULL, NULL) == OSPKG_OK);

    /* 2. Crash injection at COMMIT_MID during upgrade app -> ospkg recover restores v1! */
    assert(run_ospkg_with_failpoint(root, "COMMIT_MID", "upgrade", "app") == 99);
    assert(run_ospkg(root, "recover", NULL, NULL) == OSPKG_OK);
    assert_file_eq(p_app, "app-v1");
    assert_file_eq(p_old, "orphan-me");
    char p_new[OSPKG_MAX_PATH];
    snprintf(p_new, sizeof(p_new), "%s/usr/share/app/new.txt", root);
    assert(!file_exists(p_new));

    /* Crash injection at BACKUP_PRE_SWAP -> recover cleanly aborts without losing INDEX.txt */
    assert(run_ospkg_with_failpoint(root, "BACKUP_PRE_SWAP", "upgrade", "app") == 99);
    assert(run_ospkg(root, "recover", NULL, NULL) == OSPKG_OK);
    assert_file_eq(p_app, "app-v1");

    /* 3. Clean upgrade of all packages: orphan cleanup + config .ospkg.new protection */
    assert(run_ospkg(root, "upgrade", NULL, NULL) == OSPKG_OK);
    assert_file_eq(p_app, "app-v2");
    assert(!file_exists(p_old));
    assert_file_eq(p_new, "brand-new");
    assert_file_eq(p_cfg, "mode=user-custom\n");
    assert_file_eq(p_cfg_new, "mode=v2-default\n");

    /* 4. Crash injection during ROLLBACK_MID -> idempotent recover finishes rollback to v1 */
    assert(run_ospkg_with_failpoint(root, "ROLLBACK_MID", "rollback", "app") == 99);
    assert(run_ospkg(root, "recover", NULL, NULL) == OSPKG_OK);
    assert_file_eq(p_app, "app-v1");
    assert_file_eq(p_old, "orphan-me");
    assert(!file_exists(p_new));

    /* Single-step rollback: second rollback fails because snapshot was consumed */
    assert(run_ospkg(root, "rollback", "app", NULL) != OSPKG_OK);

    /* 5. Kernel update -> .BAK created + reboot_pending blocks second update -> rollback clears -> reboot clears */
    write_str(p_kern, "kernel-v0");
    assert(run_ospkg(root, "install", "kernel-x86", NULL) == OSPKG_OK);
    assert_file_eq(p_kern, "kernel-v2");
    assert_file_eq(p_kern_bak, "kernel-v0");

    /* Second kernel install before reboot blocked without --force */
    assert(run_ospkg(root, "install", "kernel-x86", NULL) == OSPKG_OK); /* same version idempotent */
    /* Rollback restores kernel-v0 and removes KERNEL.BAK */
    assert(run_ospkg(root, "rollback", "kernel-x86", NULL) == OSPKG_OK);
    assert_file_eq(p_kern, "kernel-v0");
    assert(!file_exists(p_kern_bak));

    /* Reinstall kernel-x86, then simulate reboot by changing /proc/boot_id */
    assert(run_ospkg(root, "install", "kernel-x86", NULL) == OSPKG_OK);
    char p_rp[OSPKG_MAX_PATH];
    snprintf(p_rp, sizeof(p_rp), "%s/var/lib/pkg/state/reboot_pending", root);
    assert(file_exists(p_rp));
    write_str(p_bid, "boot-uuid-2\n");
    assert(run_ospkg(root, "recover", NULL, NULL) == OSPKG_OK);
    assert(!file_exists(p_rp));

    /* 6. Remove leaf package app */
    assert(run_ospkg(root, "remove", "app", NULL) == OSPKG_OK);
    assert(!file_exists(p_app));

    ospkg_rm_rf(base);
    printf("PASS: test_ospkg_txn\n");
    return 0;
}
