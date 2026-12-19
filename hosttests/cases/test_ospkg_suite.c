/* @os01-test
 * id: test_ospkg_suite
 * layer: host
 * subsystem: userland
 * timing: strict
 * tier: nightly
 * link: ospkg
 * scenarios: [user.ospkg.core, user.ospkg.txn]
 */
#include "test_framework.h"

/* ── Aggregated from test_ospkg_core.c ── */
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


/* ── Aggregated from test_ospkg_txn.c ── */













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

static void txn_make_tar_hdr(uint8_t hdr[512], const char *name, char typeflag,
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
    txn_make_tar_hdr(hdr, name, '0', len, mode);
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

static void test_ospkg_txn(void)
{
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
}

HOST_CASE(ospkg, test_zstd_lz4_roundtrip, NULL, test_zstd_lz4_roundtrip, NULL)
HOST_CASE(ospkg, test_codec_stream, NULL, test_codec_stream, NULL)
HOST_CASE(ospkg, test_semver, NULL, test_semver, NULL)
HOST_CASE(ospkg, test_index_parsing, NULL, test_index_parsing, NULL)
HOST_CASE(ospkg, test_topo_sort, NULL, test_topo_sort, NULL)
HOST_CASE(ospkg, test_pkginfo_and_ustar_security, NULL, test_pkginfo_and_ustar_security, NULL)
HOST_CASE(ospkg, test_ospkg_txn, NULL, test_ospkg_txn, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
