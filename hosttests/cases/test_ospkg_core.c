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
#include "ospkg_codec.h"
#include "zstd.h"
#include "lz4frame.h"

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

static void write_file_bytes(const char *path, const void *buf, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    assert(write(fd, buf, len) == (ssize_t)len);
    close(fd);
}

static uint8_t *read_file_bytes(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    assert(f != NULL);
    assert(fseek(f, 0, SEEK_END) == 0);
    long sz = ftell(f);
    assert(sz >= 0);
    assert(fseek(f, 0, SEEK_SET) == 0);
    uint8_t *buf = (uint8_t *)malloc((size_t)sz + 1);
    assert(buf != NULL);
    if (sz > 0) {
        assert(fread(buf, 1, (size_t)sz, f) == (size_t)sz);
    }
    fclose(f);
    *out_len = (size_t)sz;
    return buf;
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

static void zstd_file(const char *tar_path, const char *zst_path)
{
    size_t raw_len = 0;
    uint8_t *raw = read_file_bytes(tar_path, &raw_len);
    size_t cap = ZSTD_compressBound(raw_len);
    uint8_t *out = (uint8_t *)malloc(cap);
    assert(out != NULL);

    ZSTD_CCtx *cctx = ZSTD_createCCtx();
    assert(cctx != NULL);
    assert(!ZSTD_isError(ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, 3)));
    assert(!ZSTD_isError(ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 1)));
    size_t csz = ZSTD_compress2(cctx, out, cap, raw, raw_len);
    assert(!ZSTD_isError(csz));
    ZSTD_freeCCtx(cctx);

    write_file_bytes(zst_path, out, csz);
    free(out);
    free(raw);
}

static void lz4_file(const char *tar_path, const char *lz4_path)
{
    size_t raw_len = 0;
    uint8_t *raw = read_file_bytes(tar_path, &raw_len);

    LZ4F_preferences_t prefs;
    memset(&prefs, 0, sizeof(prefs));
    prefs.frameInfo.blockSizeID = LZ4F_max64KB;
    prefs.frameInfo.blockMode = LZ4F_blockLinked;
    prefs.frameInfo.contentChecksumFlag = LZ4F_contentChecksumEnabled;

    size_t cap = LZ4F_compressFrameBound(raw_len, &prefs);
    uint8_t *out = (uint8_t *)malloc(cap);
    assert(out != NULL);

    size_t csz = LZ4F_compressFrame(out, cap, raw, raw_len, &prefs);
    assert(!LZ4F_isError(csz));

    write_file_bytes(lz4_path, out, csz);
    free(out);
    free(raw);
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

static void test_zstd_lz4_roundtrip(void)
{
    const size_t sizes[] = { 0, 1, 37, 4096, 262144 };
    for (size_t si = 0; si < sizeof(sizes) / sizeof(sizes[0]); si++) {
        size_t n = sizes[si];
        uint8_t *src = (uint8_t *)malloc(n ? n : 1);
        assert(src != NULL);
        for (size_t i = 0; i < n; i++) {
            src[i] = (uint8_t)((i * 31u + (i >> 8)) & 0xFFu);
        }

        /* Zstd round-trip */
        size_t zcap = ZSTD_compressBound(n);
        uint8_t *zbuf = (uint8_t *)malloc(zcap);
        uint8_t *zout = (uint8_t *)malloc(n ? n : 1);
        assert(zbuf && zout);
        size_t zsz = ZSTD_compress(zbuf, zcap, src, n, 3);
        assert(!ZSTD_isError(zsz));
        size_t zdec = ZSTD_decompress(zout, n, zbuf, zsz);
        assert(!ZSTD_isError(zdec));
        assert(zdec == n);
        if (n > 0) {
            assert(memcmp(src, zout, n) == 0);
        }
        free(zbuf);
        free(zout);

        /* LZ4 frame round-trip */
        LZ4F_preferences_t prefs;
        memset(&prefs, 0, sizeof(prefs));
        prefs.frameInfo.blockSizeID = LZ4F_max64KB;
        prefs.frameInfo.contentChecksumFlag = LZ4F_contentChecksumEnabled;
        size_t lcap = LZ4F_compressFrameBound(n, &prefs);
        uint8_t *lbuf = (uint8_t *)malloc(lcap);
        uint8_t *lout = (uint8_t *)malloc(n ? n : 1);
        assert(lbuf && lout);
        size_t lsz = LZ4F_compressFrame(lbuf, lcap, src, n, &prefs);
        assert(!LZ4F_isError(lsz));

        LZ4F_dctx *dctx = NULL;
        assert(!LZ4F_isError(LZ4F_createDecompressionContext(&dctx, LZ4F_VERSION)));
        size_t src_pos = 0, dst_pos = 0, hint = 1;
        while (src_pos < lsz && hint != 0) {
            size_t srem = lsz - src_pos;
            size_t drem = n - dst_pos;
            hint = LZ4F_decompress(dctx, lout + dst_pos, &drem, lbuf + src_pos, &srem, NULL);
            assert(!LZ4F_isError(hint));
            src_pos += srem;
            dst_pos += drem;
        }
        assert(hint == 0 && src_pos == lsz && dst_pos == n);
        if (n > 0) {
            assert(memcmp(src, lout, n) == 0);
        }
        LZ4F_freeDecompressionContext(dctx);
        free(lbuf);
        free(lout);
        free(src);
    }
}

typedef struct {
    const uint8_t *data;
    size_t len;
    size_t pos;
    size_t chunk;
} mem_reader_t;

static int mem_read_cb(void *ctx, uint8_t *buf, size_t cap, size_t *got)
{
    mem_reader_t *r = (mem_reader_t *)ctx;
    size_t n = r->len - r->pos;
    if (n > cap) n = cap;
    if (r->chunk != 0 && n > r->chunk) n = r->chunk;
    if (n > 0) {
        memcpy(buf, r->data + r->pos, n);
    }
    r->pos += n;
    *got = n;
    return 0;
}

static ssize_t codec_decode_all(ospkg_codec_t codec,
                                const uint8_t *in, size_t in_len, size_t chunk,
                                uint64_t max_out,
                                uint8_t *out, size_t out_cap,
                                int *finish_rc, ospkg_codec_error_t *err)
{
    mem_reader_t r = { in, in_len, 0, chunk };
    ospkg_codec_stream_t st;
    assert(ospkg_codec_stream_init(&st, codec, mem_read_cb, &r, max_out) == 0);
    size_t produced = 0;
    ssize_t n;
    for (;;) {
        uint8_t tmp[97];
        n = ospkg_codec_stream_read(&st, tmp, sizeof(tmp));
        if (n <= 0) break;
        assert(produced + (size_t)n <= out_cap);
        memcpy(out + produced, tmp, (size_t)n);
        produced += (size_t)n;
    }
    *err = st.error;
    if (n == 0) {
        *finish_rc = ospkg_codec_stream_finish(&st);
        if (*finish_rc != 0) *err = st.error;
    } else {
        *finish_rc = -1;
    }
    ospkg_codec_stream_close(&st);
    return n;
}

static void test_codec_stream(void)
{
    const uint8_t zmagic[4] = { OSPKG_CODEC_ZSTD_MAGIC_0, OSPKG_CODEC_ZSTD_MAGIC_1,
                                OSPKG_CODEC_ZSTD_MAGIC_2, OSPKG_CODEC_ZSTD_MAGIC_3 };
    const uint8_t lmagic[4] = { OSPKG_CODEC_LZ4_MAGIC_0, OSPKG_CODEC_LZ4_MAGIC_1,
                                OSPKG_CODEC_LZ4_MAGIC_2, OSPKG_CODEC_LZ4_MAGIC_3 };
    const uint8_t gmagic[2] = { OSPKG_CODEC_GZIP_MAGIC_0, OSPKG_CODEC_GZIP_MAGIC_1 };
    assert(ospkg_codec_detect(zmagic, sizeof(zmagic)) == OSPKG_CODEC_ZSTD);
    assert(ospkg_codec_detect(lmagic, sizeof(lmagic)) == OSPKG_CODEC_LZ4);
    assert(ospkg_codec_detect(gmagic, sizeof(gmagic)) == OSPKG_CODEC_GZIP);
    assert(ospkg_codec_detect(zmagic, 3) == OSPKG_CODEC_NONE);
    assert(ospkg_codec_detect((const uint8_t *)"raw!", 4) == OSPKG_CODEC_NONE);
    assert(ospkg_codec_detect(NULL, 4) == OSPKG_CODEC_NONE);

    const size_t n = 40000;
    uint8_t *src = (uint8_t *)malloc(n);
    uint8_t *out = (uint8_t *)malloc(n);
    assert(src && out);
    for (size_t i = 0; i < n; i++) {
        src[i] = (uint8_t)((i * 17u + (i >> 7)) & 0xFFu);
    }

    /* Zstd round-trip through the shared streaming decoder with tiny chunks. */
    size_t zcap = ZSTD_compressBound(n);
    uint8_t *zbuf = (uint8_t *)malloc(zcap + 4);
    assert(zbuf);
    size_t zsz = ZSTD_compress(zbuf, zcap, src, n, 3);
    assert(!ZSTD_isError(zsz));

    int finish_rc = 0;
    ospkg_codec_error_t err = OSPKG_CODEC_ERR_NONE;
    ssize_t rc = codec_decode_all(OSPKG_CODEC_ZSTD, zbuf, zsz, 7, 0,
                                  out, n, &finish_rc, &err);
    assert(rc == 0 && finish_rc == 0 && err == OSPKG_CODEC_ERR_NONE);
    assert(memcmp(out, src, n) == 0);

    /* Truncated + trailing + output-cap handling. */
    rc = codec_decode_all(OSPKG_CODEC_ZSTD, zbuf, zsz - 4, 13, 0,
                          out, n, &finish_rc, &err);
    assert(rc == -1 && err == OSPKG_CODEC_ERR_TRUNCATED);

    memcpy(zbuf + zsz, "JUNK", 4);
    rc = codec_decode_all(OSPKG_CODEC_ZSTD, zbuf, zsz + 4, 13, 0,
                          out, n, &finish_rc, &err);
    assert(rc == -1 && err == OSPKG_CODEC_ERR_TRAILING);

    rc = codec_decode_all(OSPKG_CODEC_ZSTD, zbuf, zsz, 13, n - 1,
                          out, n, &finish_rc, &err);
    assert(rc == -1 && err == OSPKG_CODEC_ERR_LIMIT);

    /* LZ4 frame round-trip through the same shared decoder. */
    LZ4F_preferences_t prefs;
    memset(&prefs, 0, sizeof(prefs));
    prefs.frameInfo.blockSizeID = LZ4F_max64KB;
    prefs.frameInfo.contentChecksumFlag = LZ4F_contentChecksumEnabled;
    size_t lcap = LZ4F_compressFrameBound(n, &prefs);
    uint8_t *lbuf = (uint8_t *)malloc(lcap + 4);
    assert(lbuf);
    size_t lsz = LZ4F_compressFrame(lbuf, lcap, src, n, &prefs);
    assert(!LZ4F_isError(lsz));

    rc = codec_decode_all(OSPKG_CODEC_LZ4, lbuf, lsz, 11, 0,
                          out, n, &finish_rc, &err);
    assert(rc == 0 && finish_rc == 0 && err == OSPKG_CODEC_ERR_NONE);
    assert(memcmp(out, src, n) == 0);

    rc = codec_decode_all(OSPKG_CODEC_LZ4, lbuf, lsz - 4, 11, 0,
                          out, n, &finish_rc, &err);
    assert(rc == -1 && err == OSPKG_CODEC_ERR_TRUNCATED);

    memcpy(lbuf + lsz, "JUNK", 4);
    rc = codec_decode_all(OSPKG_CODEC_LZ4, lbuf, lsz + 4, 11, 0,
                          out, n, &finish_rc, &err);
    assert(rc == -1 && err == OSPKG_CODEC_ERR_TRAILING);

    free(zbuf);
    free(lbuf);
    free(src);
    free(out);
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
             "demo\t0.1.0\tany\tany\tuser\t100\t%s\tpackages/demo-any.tar.zst\t-\n"
             "demo\t0.2.0\tx86_64\tany\tuser\t200\t%s\tpackages/demo-x86.tar.zst\tlibc>=0.1.0\n"
             "onlyarm\t0.1.0\taarch64\trpi5\tkernel\t300\t%s\tpackages/k.tar.lz4\t-\n",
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
             "demo\t0.1.0\tx86_64\tany\tuser\t100\t%s\tpackages/d.tar.zst\t-\r\n", sha);
    assert(ospkg_parse_index_buf(buf, strlen(buf), "x86_64", &idx) != 0);

    /* Duplicate (name, arch) rejected */
    snprintf(buf, sizeof(buf),
             "demo\t0.1.0\tx86_64\tany\tuser\t100\t%s\tpackages/d1.tar.zst\t-\n"
             "demo\t0.2.0\tx86_64\tany\tuser\t100\t%s\tpackages/d2.tar.zst\t-\n",
             sha, sha);
    assert(ospkg_parse_index_buf(buf, strlen(buf), "x86_64", &idx) != 0);

    /* Embedded NUL rejected */
    snprintf(buf, sizeof(buf),
             "demo\t0.1.0\tx86_64\tany\tuser\t100\t%s\tpackages/d.tar.zst\t-\n", sha);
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

    char tar_p[OSPKG_MAX_PATH], zst_p[OSPKG_MAX_PATH], lz4_p[OSPKG_MAX_PATH],
         gz_p[OSPKG_MAX_PATH], bad_p[OSPKG_MAX_PATH], stg_p[OSPKG_MAX_PATH];
    snprintf(tar_p, sizeof(tar_p), "%s/test.tar", tmpdir);
    snprintf(zst_p, sizeof(zst_p), "%s/test.tar.zst", tmpdir);
    snprintf(lz4_p, sizeof(lz4_p), "%s/test.tar.lz4", tmpdir);
    snprintf(gz_p, sizeof(gz_p), "%s/test.tar.gz", tmpdir);
    snprintf(bad_p, sizeof(bad_p), "%s/bad.pkg", tmpdir);
    snprintf(stg_p, sizeof(stg_p), "%s/stage", tmpdir);

    /* 1. Zip-Slip ("rootfs/../etc/pwn") rejected (tested via zstd) */
    FILE *f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    append_tar_reg(f, "rootfs/../etc/pwn", "bad", 0644);
    append_tar_eof(f);
    fclose(f);
    zstd_file(tar_p, zst_p);

    ospkg_file_list_t fl;
    assert(ospkg_verify_and_stage_pkg(&ctx, zst_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

    /* 2. Symlink entry rejected (tested via lz4) */
    f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    uint8_t sym_hdr[512];
    make_tar_hdr(sym_hdr, "rootfs/usr/bin/link", '2', 0, 0777, "/etc/passwd");
    assert(fwrite(sym_hdr, 1, 512, f) == 512);
    append_tar_eof(f);
    fclose(f);
    lz4_file(tar_p, lz4_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, lz4_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

    /* 3. user package touching /boot/ rejected (tested via zstd) */
    f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    append_tar_reg(f, "rootfs/boot/KERNEL.BIN", "bad", 0644);
    append_tar_eof(f);
    fclose(f);
    zstd_file(tar_p, zst_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, zst_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

    /* 4. Valid user package accepted in .tar.zst, .tar.lz4, and legacy .tar.gz */
    f = fopen(tar_p, "wb");
    assert(f != NULL);
    append_tar_reg(f, "PKGINFO", good_pi, 0644);
    append_tar_reg(f, "rootfs/usr/bin/demo", "hello-v1", 0755);
    append_tar_eof(f);
    fclose(f);

    /* 4a. Uncompressed raw .tar rejected */
    assert(ospkg_verify_and_stage_pkg(&ctx, tar_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

    /* 4b. .tar.zst accepted */
    zstd_file(tar_p, zst_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, zst_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_OK);
    assert(fl.count == 1);
    assert(strcmp(fl.entries[0].path, "/usr/bin/demo") == 0);
    ospkg_file_list_free(&fl);

    /* 4c. .tar.lz4 accepted */
    lz4_file(tar_p, lz4_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, lz4_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_OK);
    assert(fl.count == 1);
    assert(strcmp(fl.entries[0].path, "/usr/bin/demo") == 0);
    ospkg_file_list_free(&fl);

    /* 4d. legacy .tar.gz accepted */
    gzip_file(tar_p, gz_p);
    assert(ospkg_verify_and_stage_pkg(&ctx, gz_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_OK);
    assert(fl.count == 1);
    assert(strcmp(fl.entries[0].path, "/usr/bin/demo") == 0);
    ospkg_file_list_free(&fl);

    /* 4e. Corrupted, truncated, and trailing-garbage .tar.zst rejected */
    {
        size_t zlen = 0;
        uint8_t *zraw = read_file_bytes(zst_p, &zlen);
        assert(zlen > 16);

        /* Truncated */
        write_file_bytes(bad_p, zraw, zlen - 4);
        assert(ospkg_verify_and_stage_pkg(&ctx, bad_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

        /* Bit-flipped checksum / payload */
        zraw[zlen - 1] ^= 0xFFu;
        write_file_bytes(bad_p, zraw, zlen);
        assert(ospkg_verify_and_stage_pkg(&ctx, bad_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);
        zraw[zlen - 1] ^= 0xFFu;

        /* Trailing garbage after valid zstd frame */
        uint8_t *trail = (uint8_t *)malloc(zlen + 4);
        assert(trail != NULL);
        memcpy(trail, zraw, zlen);
        trail[zlen] = 0xDE; trail[zlen + 1] = 0xAD;
        trail[zlen + 2] = 0xBE; trail[zlen + 3] = 0xEF;
        write_file_bytes(bad_p, trail, zlen + 4);
        assert(ospkg_verify_and_stage_pkg(&ctx, bad_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);
        free(trail);
        free(zraw);
    }

    /* 4f. Corrupted, truncated, and trailing-garbage .tar.lz4 rejected */
    {
        size_t llen = 0;
        uint8_t *lraw = read_file_bytes(lz4_p, &llen);
        assert(llen > 16);

        /* Truncated */
        write_file_bytes(bad_p, lraw, llen - 4);
        assert(ospkg_verify_and_stage_pkg(&ctx, bad_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);

        /* Bit-flipped checksum */
        lraw[llen - 1] ^= 0xFFu;
        write_file_bytes(bad_p, lraw, llen);
        assert(ospkg_verify_and_stage_pkg(&ctx, bad_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);
        lraw[llen - 1] ^= 0xFFu;

        /* Trailing garbage after valid lz4 frame */
        uint8_t *trail = (uint8_t *)malloc(llen + 4);
        assert(trail != NULL);
        memcpy(trail, lraw, llen);
        trail[llen] = 0xCA; trail[llen + 1] = 0xFE;
        trail[llen + 2] = 0xBA; trail[llen + 3] = 0xBE;
        write_file_bytes(bad_p, trail, llen + 4);
        assert(ospkg_verify_and_stage_pkg(&ctx, bad_p, NULL, stg_p, &pi, &fl, NULL) == OSPKG_ERR_VERIFY);
        free(trail);
        free(lraw);
    }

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



static int run_ospkg_args_v2(const char *root, const char *const *extra, size_t n)
{
    char *argv[32];
    int argc = 0;
    argv[argc++] = (char *)"ospkg";
    if (root) {
        argv[argc++] = (char *)"--root";
        argv[argc++] = (char *)root;
    }
    for (size_t i = 0; i < n; i++) {
        assert(argc < 30);
        argv[argc++] = (char *)extra[i];
    }
    argv[argc] = NULL;
    return ospkg_main(argc, argv);
}

static void make_v2_root(char *out, size_t out_sz)
{
    char tmpl[] = "/tmp/ospkg_v2_core_XXXXXX";
    char *r = mkdtemp(tmpl);
    assert(r != NULL);
    snprintf(out, out_sz, "%s", r);
    char proc_dir[OSPKG_MAX_PATH];
    snprintf(proc_dir, sizeof(proc_dir), "%s/proc", out);
    assert(ospkg_mkdir_p(proc_dir, 0755) == 0);
    char p[OSPKG_MAX_PATH];
    snprintf(p, sizeof(p), "%s/proc/platform", out);
    write_file_str(p, "x86_64-uefi\n");
    snprintf(p, sizeof(p), "%s/proc/boot_id", out);
    write_file_str(p, "boot-v2\n");
}

static void assert_file_bytes_eq(const char *path, const char *expected)
{
    char *buf = NULL;
    size_t len = 0;
    assert(ospkg_read_file_all(path, 1024 * 1024, &buf, &len) == 0);
    assert(strcmp(buf, expected) == 0);
    free(buf);
}

static void test_v2_fixture_and_lifecycle(void)
{
    setenv("OSPKG_ARCH", "x86_64", 1);
    char valid_dir[OSPKG_MAX_PATH], expected_dir[OSPKG_MAX_PATH], corrupt_dir[OSPKG_MAX_PATH];
    snprintf(valid_dir, sizeof(valid_dir), "%s/valid", OSPKG_FIXTURE_DIR);
    snprintf(expected_dir, sizeof(expected_dir), "%s/expected", OSPKG_FIXTURE_DIR);
    snprintf(corrupt_dir, sizeof(corrupt_dir), "%s/corrupt", OSPKG_FIXTURE_DIR);

    /* 1. Valid snapshot loads strictly and all corrupt samples are rejected. */
    char root[OSPKG_MAX_PATH];
    make_v2_root(root, sizeof(root));
    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, root);
    ospkg_index_t idx;
    assert(ospkg_load_local_repo_index(&ctx, valid_dir, &idx) == 0);
    assert(idx.format == 2);
    assert(strcmp(idx.snapshot, "fixture-local") == 0);
    assert(strcmp(idx.target, "x86_64-clang") == 0);
    assert(idx.count == 5);
    ospkg_index_free(&idx);

    /* cross-platform is rejected at index load; other corrupt cases by C install. */
    char foreign_dir[OSPKG_MAX_PATH];
    snprintf(foreign_dir, sizeof(foreign_dir), "%s/cross-platform", corrupt_dir);
    assert(ospkg_load_local_repo_index(&ctx, foreign_dir, &idx) != 0);

    struct {
        const char *name;
        const char *roots[3];
        size_t nroots;
    } corrupt_cases[] = {
        { "identity-mismatch", { "alpha", NULL, NULL }, 1 },
        { "manifest-mismatch", { "beta", NULL, NULL }, 1 },
        { "cross-platform", { "foreign", NULL, NULL }, 1 },
        { "duplicate-path", { "alpha", "beta", NULL }, 2 },
        { "host-package", { "hosttool", NULL, NULL }, 1 },
    };
    for (size_t c = 0; c < sizeof(corrupt_cases) / sizeof(corrupt_cases[0]); c++) {
        char croot[OSPKG_MAX_PATH], cdir[OSPKG_MAX_PATH];
        make_v2_root(croot, sizeof(croot));
        snprintf(cdir, sizeof(cdir), "%s/%s", corrupt_dir, corrupt_cases[c].name);
        const char *args[8];
        size_t n = 0;
        args[n++] = "--local-repo";
        args[n++] = cdir;
        args[n++] = "install";
        for (size_t r = 0; r < corrupt_cases[c].nroots; r++) {
            args[n++] = corrupt_cases[c].roots[r];
        }
        assert(run_ospkg_args_v2(croot, args, n) != OSPKG_OK);
        char badp[OSPKG_MAX_PATH];
        struct stat st;
        snprintf(badp, sizeof(badp), "%s/var/lib/pkg/installed.db", croot);
        assert(lstat(badp, &st) != 0);
        snprintf(badp, sizeof(badp), "%s/bin/app", croot);
        assert(lstat(badp, &st) != 0);
        ospkg_rm_rf(croot);
    }
    ospkg_rm_rf(root);

    /* 2. Dry-run is strictly zero-write and refuses pending transactions/locks. */
    make_v2_root(root, sizeof(root));
    const char *dry_args[] = { "--local-repo", valid_dir, "--dry-run", "install", "app" };
    assert(run_ospkg_args_v2(root, dry_args, 5) == OSPKG_OK);
    char probe[OSPKG_MAX_PATH];
    struct stat st;
    snprintf(probe, sizeof(probe), "%s/var", root);
    assert(lstat(probe, &st) != 0);
    snprintf(probe, sizeof(probe), "%s/bin", root);
    assert(lstat(probe, &st) != 0);
    snprintf(probe, sizeof(probe), "%s/lib", root);
    assert(lstat(probe, &st) != 0);

    /* Pending transaction: dry-run must report and not recover. */
    char pkgdir[OSPKG_MAX_PATH];
    snprintf(pkgdir, sizeof(pkgdir), "%s/var/lib/pkg/state", root);
    assert(ospkg_mkdir_p(pkgdir, 0755) == 0);
    char txnlog[OSPKG_MAX_PATH];
    snprintf(txnlog, sizeof(txnlog), "%s/txn.log", pkgdir);
    write_file_str(txnlog, "op=install\nstate=COMMIT\nname=app\n");
    assert(run_ospkg_args_v2(root, dry_args, 5) == OSPKG_ERR_RECOVER);
    assert(lstat(txnlog, &st) == 0);
    unlink(txnlog);
    ospkg_rm_rf(pkgdir);

    /* Held lock: dry-run probes read-only and refuses. */
    char lockdir[OSPKG_MAX_PATH], lockowner[OSPKG_MAX_PATH];
    snprintf(lockdir, sizeof(lockdir), "%s/var/lib/pkg/lock", root);
    assert(ospkg_mkdir_p(lockdir, 0755) == 0);
    snprintf(lockowner, sizeof(lockowner), "%s/owner", lockdir);
    char owner[128];
    snprintf(owner, sizeof(owner), "pid=%ld\nboot_id=boot-v2\n", (long)getpid());
    write_file_str(lockowner, owner);
    assert(run_ospkg_args_v2(root, dry_args, 5) == OSPKG_ERR_LOCK);
    ospkg_rm_rf(root);

    /* 3. Install the full valid root set; compare C file tables to fixture. */
    make_v2_root(root, sizeof(root));
    const char *install_args[] = {
        "--local-repo", valid_dir, "install", "init", "busybox", "app"
    };
    assert(run_ospkg_args_v2(root, install_args, 6) == OSPKG_OK);
    ospkg_ctx_init(&ctx, root);
    ospkg_db_t db;
    assert(ospkg_db_load(&ctx, &db) == 0);
    assert(db.format == 2);
    assert(strcmp(db.target, "x86_64-clang") == 0);
    assert(strcmp(db.arch, "x86_64") == 0);
    assert(strcmp(db.platform, "x86_64-uefi") == 0);
    assert(strcmp(db.abi, "x86_64-sysv") == 0);
    assert(strcmp(db.snapshot, "fixture-local") == 0);
    assert(db.count == 4);
    const ospkg_db_entry_t *de = ospkg_db_find_const(&db, "init");
    assert(de && strcmp(de->disposition, "protected") == 0);
    de = ospkg_db_find_const(&db, "busybox");
    assert(de && strcmp(de->disposition, "explicit") == 0);
    de = ospkg_db_find_const(&db, "libfoo");
    assert(de && strcmp(de->disposition, "dependency") == 0);
    de = ospkg_db_find_const(&db, "app");
    assert(de && strcmp(de->disposition, "explicit") == 0);
    ospkg_db_free(&db);

    const char *pkgs[] = { "init", "busybox", "libfoo", "app" };
    for (size_t i = 0; i < 4; i++) {
        char got[OSPKG_MAX_PATH], exp[OSPKG_MAX_PATH];
        snprintf(got, sizeof(got), "%s/var/lib/pkg/files/%s.list", root, pkgs[i]);
        snprintf(exp, sizeof(exp), "%s/files/%s.list", expected_dir, pkgs[i]);
        char *gbuf = NULL, *ebuf = NULL;
        size_t glen = 0, elen = 0;
        assert(ospkg_read_file_all(got, 65536, &gbuf, &glen) == 0);
        assert(ospkg_read_file_all(exp, 65536, &ebuf, &elen) == 0);
        assert(glen == elen);
        assert(memcmp(gbuf, ebuf, glen) == 0);
        free(gbuf);
        free(ebuf);
    }
    assert(ospkg_verify_installed(&ctx) == OSPKG_OK);
    const char *owner_args[] = { "owner", "/etc/app.conf" };
    const char *files_args[] = { "files", "app" };
    assert(run_ospkg_args_v2(root, owner_args, 2) == OSPKG_OK);
    assert(run_ospkg_args_v2(root, files_args, 2) == OSPKG_OK);

    /* verify reports locally modified config. */
    char conf[OSPKG_MAX_PATH];
    snprintf(conf, sizeof(conf), "%s/etc/app.conf", root);
    write_file_str(conf, "changed\n");
    assert(ospkg_verify_installed(&ctx) == OSPKG_ERR_VERIFY);

    /* owner of unknown path prints nothing and succeeds. */
    const char *owner_none[] = { "owner", "/not/owned" };
    assert(run_ospkg_args_v2(root, owner_none, 2) == OSPKG_OK);
    ospkg_rm_rf(root);

    /* 4. Unregistered existing file is rejected before any write. */
    make_v2_root(root, sizeof(root));
    char bin_app[OSPKG_MAX_PATH];
    snprintf(bin_app, sizeof(bin_app), "%s/bin", root);
    assert(ospkg_mkdir_p(bin_app, 0755) == 0);
    snprintf(bin_app, sizeof(bin_app), "%s/bin/app", root);
    write_file_str(bin_app, "unmanaged");
    const char *unreg_args[] = { "--local-repo", valid_dir, "install", "app" };
    assert(run_ospkg_args_v2(root, unreg_args, 4) == OSPKG_ERR_VERIFY);
    assert_file_bytes_eq(bin_app, "unmanaged");
    snprintf(probe, sizeof(probe), "%s/lib/libfoo.so", root);
    assert(lstat(probe, &st) != 0);

    /* A forged residue list with a non-config entry is not trusted. */
    char files_dir[OSPKG_MAX_PATH], fake_list[OSPKG_MAX_PATH];
    snprintf(files_dir, sizeof(files_dir), "%s/var/lib/pkg/files", root);
    assert(ospkg_mkdir_p(files_dir, 0755) == 0);
    snprintf(fake_list, sizeof(fake_list), "%s/app.list", files_dir);
    char sha_unmanaged[OSPKG_MAX_SHA256];
    assert(ospkg_sha256_file(bin_app, sha_unmanaged) == 0);
    char fake_content[OSPKG_MAX_PATH * 2];
    snprintf(fake_content, sizeof(fake_content),
             "# ospkg-files-v2\n"
             "# format=2 owner=app\n"
             "file\troot\t/bin/app\tapp\t0644\t%s\t9\t-\tmanaged\n",
             sha_unmanaged);
    write_file_str(fake_list, fake_content);
    assert(run_ospkg_args_v2(root, unreg_args, 4) == OSPKG_ERR_VERIFY);
    assert_file_bytes_eq(bin_app, "unmanaged");
    assert(lstat(probe, &st) != 0);
    ospkg_rm_rf(root);
}

int main(void)
{
    test_zstd_lz4_roundtrip();
    test_codec_stream();
    test_semver();
    test_index_parsing();
    test_topo_sort();
    test_pkginfo_and_ustar_security();
    test_v2_fixture_and_lifecycle();
    printf("PASS: test_ospkg_core\n");
    return 0;
}
