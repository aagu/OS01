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
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <arpa/inet.h>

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

    /* Every supported AArch64 product platform is accepted (OPI6P included). */
    assert(ospkg_validate_platform("opi6plus"));
    assert(ospkg_validate_platform("dragon-q8b"));
    assert(ospkg_validate_platform("rpi5"));
    assert(ospkg_validate_platform("qemu-virt"));
    assert(!ospkg_validate_platform("unknown-board"));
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

static void txn_assert_file_bytes_eq(const char *path, const char *expected,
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
        txn_assert_file_bytes_eq(p_bin, orig, orig_len);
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

    /* 6. Essential (protected) v2 package refuses online removal; rollback without snapshot fails. */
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

static void test_lock_error_messages(void)
{
    setenv("OSPKG_ARCH", "x86_64", 1);
    char base[] = "/tmp/ospkg_lockmsg_XXXXXX";
    assert(mkdtemp(base) != NULL);
    char root[OSPKG_MAX_PATH];
    snprintf(root, sizeof(root), "%s/root", base);

    char proc_dir[OSPKG_MAX_PATH], p[OSPKG_MAX_PATH];
    snprintf(proc_dir, sizeof(proc_dir), "%s/proc", root);
    assert(ospkg_mkdir_p(proc_dir, 0755) == 0);
    snprintf(p, sizeof(p), "%s/proc/boot_id", root);
    write_file_str(p, "boot-lock-msg\n");

    /* I/O failure: /var/lib/pkg exists as a regular file so mkdir_p fails. */
    snprintf(p, sizeof(p), "%s/var/lib", root);
    assert(ospkg_mkdir_p(p, 0755) == 0);
    snprintf(p, sizeof(p), "%s/var/lib/pkg", root);
    write_file_str(p, "not-a-directory");

    char err_path[OSPKG_MAX_PATH];
    snprintf(err_path, sizeof(err_path), "%s/stderr1", base);
    int err_fd = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(err_fd >= 0);
    int saved_err = dup(STDERR_FILENO);
    assert(saved_err >= 0);
    assert(dup2(err_fd, STDERR_FILENO) >= 0);
    close(err_fd);

    const char *recover_args[] = { "recover" };
    int rc = run_ospkg_args_v2(root, recover_args, 1);

    fflush(stderr);
    assert(dup2(saved_err, STDERR_FILENO) >= 0);
    close(saved_err);

    assert(rc == OSPKG_ERR_IO);
    char *msg = NULL;
    size_t mlen = 0;
    assert(ospkg_read_file_all(err_path, 4096, &msg, &mlen) == 0);
    assert(strstr(msg, "failed to acquire lock") != NULL);
    assert(strstr(msg, "another ospkg instance") == NULL);
    free(msg);

    /* Real lock contention still reports the lock-held message. */
    setenv("OSPKG_TEST_FORCE_LINK_LOCK", "1", 1);
    assert(unlink(p) == 0);
    assert(ospkg_mkdir_p(p, 0755) == 0);
    char lockpath[OSPKG_MAX_PATH], owner[128];
    snprintf(lockpath, sizeof(lockpath), "%s/lock", p);
    assert(ospkg_mkdir_p(lockpath, 0755) == 0);
    snprintf(p, sizeof(p), "%s/owner", lockpath);
    snprintf(owner, sizeof(owner), "pid=%ld\nboot_id=boot-lock-msg\n",
             (long)getpid());
    write_file_str(p, owner);

    snprintf(err_path, sizeof(err_path), "%s/stderr2", base);
    err_fd = open(err_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(err_fd >= 0);
    saved_err = dup(STDERR_FILENO);
    assert(saved_err >= 0);
    assert(dup2(err_fd, STDERR_FILENO) >= 0);
    close(err_fd);

    rc = run_ospkg_args_v2(root, recover_args, 1);

    fflush(stderr);
    assert(dup2(saved_err, STDERR_FILENO) >= 0);
    close(saved_err);

    assert(rc == OSPKG_ERR_LOCK);
    msg = NULL;
    mlen = 0;
    assert(ospkg_read_file_all(err_path, 4096, &msg, &mlen) == 0);
    assert(strstr(msg, "another ospkg instance holds the lock") != NULL);
    free(msg);
    unsetenv("OSPKG_TEST_FORCE_LINK_LOCK");

    ospkg_rm_rf(base);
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

static void write_tar_member_buf(FILE *tf, const char *name, const void *data,
                                 size_t len, mode_t mode)
{
    uint8_t hdr[512];
    make_tar_hdr(hdr, name, '0', (uint64_t)len, mode, NULL);
    assert(fwrite(hdr, 1, 512, tf) == 512);
    if (len > 0) {
        assert(fwrite(data, 1, len, tf) == len);
        size_t rem = len % 512;
        if (rem != 0) {
            uint8_t pad[512];
            memset(pad, 0, sizeof(pad));
            assert(fwrite(pad, 1, 512 - rem, tf) == 512 - rem);
        }
    }
}

static void build_v2_dev_pkg(const char *repo_root, const char *name,
                             const char *version, int revision,
                             const char *arch, const char *platform,
                             const char *abi, const char *type,
                             const char *deps, const char *abs_path,
                             const char *content, mode_t mode,
                             char out_sha[OSPKG_MAX_SHA256],
                             uint64_t *out_size,
                             char out_manifest_sha[OSPKG_MAX_SHA256])
{
    char obj_dir[OSPKG_MAX_PATH];
    snprintf(obj_dir, sizeof(obj_dir), "%s/objects/sha256", repo_root);
    assert(ospkg_mkdir_p(obj_dir, 0755) == 0);

    size_t clen = strlen(content);
    char file_sha[OSPKG_MAX_SHA256];
    assert(ospkg_sha256_buf(content, clen, file_sha) == 0);

    char manifest[512];
    int mlen = snprintf(manifest, sizeof(manifest), "file\t%s\t%04o\t%zu\t%s\n",
                        abs_path, (unsigned)(mode & 07777u), clen, file_sha);
    assert(mlen > 0 && (size_t)mlen < sizeof(manifest));
    assert(ospkg_sha256_buf(manifest, (size_t)mlen, out_manifest_sha) == 0);

    char pkginfo[2048];
    int plen = snprintf(
        pkginfo, sizeof(pkginfo),
        "pkg_format=2\n"
        "domain=runtime\n"
        "name=%s\n"
        "version=%s\n"
        "revision=%d\n"
        "arch=%s\n"
        "platform=%s\n"
        "abi=%s\n"
        "type=%s\n"
        "reboot_required=0\n"
        "deps=%s\n"
        "conflicts=-\n"
        "description=dev test %s\n"
        "manifest_sha256=%s\n"
        "protected=0\n"
        "test_only=0\n"
        "license=MIT\n"
        "license_files=-\n"
        "config_files=-\n"
        "instance_dirs=-\n"
        "services=-\n"
        "startup=-\n"
        "applets=-\n",
        name, version, revision, arch, platform, abi, type, deps, name,
        out_manifest_sha);
    assert(plen > 0 && (size_t)plen < sizeof(pkginfo));

    char tar_path[OSPKG_MAX_PATH], zst_path[OSPKG_MAX_PATH];
    snprintf(tar_path, sizeof(tar_path), "%s/.%s.tar", repo_root, name);
    snprintf(zst_path, sizeof(zst_path), "%s/.%s.ospkg", repo_root, name);

    FILE *tf = fopen(tar_path, "wb");
    assert(tf != NULL);
    write_tar_member_buf(tf, "PKGINFO", pkginfo, (size_t)plen, 0644);
    write_tar_member_buf(tf, "MANIFEST", manifest, (size_t)mlen, 0644);
    char rootfs_name[OSPKG_MAX_PATH];
    snprintf(rootfs_name, sizeof(rootfs_name), "rootfs%s", abs_path);
    write_tar_member_buf(tf, rootfs_name, content, clen, mode);
    uint8_t eof_blk[1024];
    memset(eof_blk, 0, sizeof(eof_blk));
    assert(fwrite(eof_blk, 1, sizeof(eof_blk), tf) == sizeof(eof_blk));
    fclose(tf);

    zstd_file(tar_path, zst_path);
    unlink(tar_path);

    struct stat st;
    assert(stat(zst_path, &st) == 0);
    *out_size = (uint64_t)st.st_size;
    assert(ospkg_sha256_file(zst_path, out_sha) == 0);

    char final_obj[OSPKG_MAX_PATH];
    snprintf(final_obj, sizeof(final_obj), "%s/%s", obj_dir, out_sha);
    assert(rename(zst_path, final_obj) == 0);
}

static void write_dev_index_v2(const char *repo_root, const char *snap,
                               const char *target, const char *arch,
                               const char *platform, const char *abi,
                               const char *rows)
{
    char dir[OSPKG_MAX_PATH], idx_path[OSPKG_MAX_PATH];
    snprintf(dir, sizeof(dir), "%s/dev/%s/%s/%s", repo_root, arch, platform, abi);
    assert(ospkg_mkdir_p(dir, 0755) == 0);
    snprintf(idx_path, sizeof(idx_path), "%s/INDEX.v2", dir);
    char buf[8192];
    int n = snprintf(buf, sizeof(buf),
                     "# ospkg-index-v2\n"
                     "# format=2 snapshot=%s channel=local target=%s arch=%s platform=%s abi=%s\n"
                     "%s",
                     snap, target, arch, platform, abi, rows);
    assert(n > 0 && (size_t)n < sizeof(buf));
    write_str(idx_path, buf);
}

static void test_dev_repo(void)
{
    char base[] = "/tmp/ospkg_dev_repo_XXXXXX";
    assert(mkdtemp(base) != NULL);

    char root[OSPKG_MAX_PATH], repo[OSPKG_MAX_PATH];
    snprintf(root, sizeof(root), "%s/root", base);
    snprintf(repo, sizeof(repo), "%s/repo", base);

    char p_proc[OSPKG_MAX_PATH], p_plat[OSPKG_MAX_PATH], p_bid[OSPKG_MAX_PATH];
    snprintf(p_proc, sizeof(p_proc), "%s/proc", root);
    assert(ospkg_mkdir_p(p_proc, 0755) == 0);
    snprintf(p_plat, sizeof(p_plat), "%s/proc/platform", root);
    snprintf(p_bid, sizeof(p_bid), "%s/proc/boot_id", root);
    write_str(p_plat, "x86_64-uefi\n");
    write_str(p_bid, "boot-dev-1\n");

    setenv("OSPKG_ARCH", "x86_64", 1);
    setenv("OSPKG_ABI", "x86_64-sysv", 1);
    setenv("OSPKG_TARGET", "x86_64-clang", 1);

    char dev_url[OSPKG_MAX_URL];
    snprintf(dev_url, sizeof(dev_url), "file://%s", repo);

    /* 1. Build v1 of libfoo + app (app depends on libfoo>=0.1.0) */
    char sha_lib1[OSPKG_MAX_SHA256], msha_lib1[OSPKG_MAX_SHA256];
    char sha_app1[OSPKG_MAX_SHA256], msha_app1[OSPKG_MAX_SHA256];
    uint64_t sz_lib1 = 0, sz_app1 = 0;
    build_v2_dev_pkg(repo, "libfoo", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "lib", "-", "/lib/libfoo.so", "libfoo-build-1", 0755,
                     sha_lib1, &sz_lib1, msha_lib1);
    build_v2_dev_pkg(repo, "app", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "user", "libfoo>=0.1.0", "/bin/app", "app-build-1", 0755,
                     sha_app1, &sz_app1, msha_app1);

    char rows[4096];
    snprintf(rows, sizeof(rows),
             "app\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\tlibfoo>=0.1.0\t-\t%s\n"
             "libfoo\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_app1, sha_app1, sha_app1, msha_app1,
             (unsigned long long)sz_lib1, sha_lib1, sha_lib1, msha_lib1);
    write_dev_index_v2(repo, "local-dev-11111111", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    /* Read-only list must not create /var/lib/pkg/cache */
    char cache_dir[OSPKG_MAX_PATH];
    snprintf(cache_dir, sizeof(cache_dir), "%s/var/lib/pkg/cache", root);
    const char *list_args[] = { "--dev-repo", dev_url, "list" };
    assert(run_v2_args(root, list_args, 3) == OSPKG_OK);
    assert(!file_exists(cache_dir));

    /* Mutual exclusion with --local-repo */
    const char *mutex_args[] = { "--dev-repo", dev_url, "--local-repo", repo, "list" };
    assert(run_v2_args(root, mutex_args, 5) == OSPKG_ERR_IO);

    /* Pre-seed production signed state file and verify --dev-repo never touches it */
    assert(ospkg_mkdir_p(cache_dir, 0755) == 0);
    char state_path[OSPKG_MAX_PATH];
    snprintf(state_path, sizeof(state_path),
             "%s/signed-testing-x86_64-x86_64-uefi-x86_64-sysv.state", cache_dir);
    const char *sentinel_state =
        "ospkg-signed-state-v2\nformat=2\nchannel=testing\narch=x86_64\n"
        "platform=x86_64-uefi\nabi=x86_64-sysv\nsequence=42\nsnapshot=2026-12-31-0001\n"
        "release_sha256=aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa\n"
        "index_sha256=bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb\n";
    write_str(state_path, sentinel_state);

    /* dev-repo update + install app (pulls libfoo too) */
    const char *upd_args[] = { "--dev-repo", dev_url, "update" };
    assert(run_v2_args(root, upd_args, 3) == OSPKG_OK);
    const char *inst_args[] = { "--dev-repo", dev_url, "install", "app" };
    assert(run_v2_args(root, inst_args, 4) == OSPKG_OK);

    char p_app[OSPKG_MAX_PATH], p_lib[OSPKG_MAX_PATH];
    snprintf(p_app, sizeof(p_app), "%s/bin/app", root);
    snprintf(p_lib, sizeof(p_lib), "%s/lib/libfoo.so", root);
    assert_file_eq(p_app, "app-build-1");
    assert_file_eq(p_lib, "libfoo-build-1");
    assert_file_eq(state_path, sentinel_state);

    /* 2. Rebuild BOTH app & libfoo with SAME version 0.1.0 & SAME rev 1 (different sha256) */
    char sha_lib2[OSPKG_MAX_SHA256], msha_lib2[OSPKG_MAX_SHA256];
    char sha_app2[OSPKG_MAX_SHA256], msha_app2[OSPKG_MAX_SHA256];
    uint64_t sz_lib2 = 0, sz_app2 = 0;
    build_v2_dev_pkg(repo, "libfoo", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "lib", "-", "/lib/libfoo.so", "libfoo-build-2-dev", 0755,
                     sha_lib2, &sz_lib2, msha_lib2);
    build_v2_dev_pkg(repo, "app", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "user", "libfoo>=0.1.0", "/bin/app", "app-build-2-dev", 0755,
                     sha_app2, &sz_app2, msha_app2);
    snprintf(rows, sizeof(rows),
             "app\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\tlibfoo>=0.1.0\t-\t%s\n"
             "libfoo\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_app2, sha_app2, sha_app2, msha_app2,
             (unsigned long long)sz_lib2, sha_lib2, sha_lib2, msha_lib2);
    write_dev_index_v2(repo, "local-dev-22222222", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    /* `ospkg --dev-repo ... upgrade app` must upgrade BOTH app and transitive dep libfoo! */
    const char *upg_app[] = { "--dev-repo", dev_url, "upgrade", "app" };
    assert(run_v2_args(root, upg_app, 4) == OSPKG_OK);
    assert_file_eq(p_app, "app-build-2-dev");
    assert_file_eq(p_lib, "libfoo-build-2-dev");
    assert_file_eq(state_path, sentinel_state);

    /* 3. Rebuild app again (same version/rev) -> `install app` without --force upgrades it */
    char sha_app3[OSPKG_MAX_SHA256], msha_app3[OSPKG_MAX_SHA256];
    uint64_t sz_app3 = 0;
    build_v2_dev_pkg(repo, "app", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "user", "libfoo>=0.1.0", "/bin/app", "app-build-3-dev", 0755,
                     sha_app3, &sz_app3, msha_app3);
    snprintf(rows, sizeof(rows),
             "app\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\tlibfoo>=0.1.0\t-\t%s\n"
             "libfoo\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_app3, sha_app3, sha_app3, msha_app3,
             (unsigned long long)sz_lib2, sha_lib2, sha_lib2, msha_lib2);
    write_dev_index_v2(repo, "local-dev-33333333", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);
    assert(run_v2_args(root, inst_args, 4) == OSPKG_OK);
    assert_file_eq(p_app, "app-build-3-dev");

    /* 4. Tampered object bytes must be rejected with OSPKG_ERR_VERIFY */
    char sha_app4[OSPKG_MAX_SHA256], msha_app4[OSPKG_MAX_SHA256];
    uint64_t sz_app4 = 0;
    build_v2_dev_pkg(repo, "app", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "user", "libfoo>=0.1.0", "/bin/app", "app-build-4-dev", 0755,
                     sha_app4, &sz_app4, msha_app4);
    char obj4[OSPKG_MAX_PATH];
    snprintf(obj4, sizeof(obj4), "%s/objects/sha256/%s", repo, sha_app4);
    write_str(obj4, "tampered-corrupt-bytes");
    snprintf(rows, sizeof(rows),
             "app\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\tlibfoo>=0.1.0\t-\t%s\n",
             (unsigned long long)sz_app4, sha_app4, sha_app4, msha_app4);
    write_dev_index_v2(repo, "local-dev-44444444", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);
    assert(run_v2_args(root, upg_app, 4) == OSPKG_ERR_VERIFY);
    assert_file_eq(p_app, "app-build-3-dev");

    /* 5. aarch64 opi6plus platform maps via ospkg_channel_platform() -> qemu-virt */
    char root_a64[OSPKG_MAX_PATH];
    snprintf(root_a64, sizeof(root_a64), "%s/root_a64", base);
    snprintf(p_proc, sizeof(p_proc), "%s/proc", root_a64);
    assert(ospkg_mkdir_p(p_proc, 0755) == 0);
    snprintf(p_plat, sizeof(p_plat), "%s/proc/platform", root_a64);
    snprintf(p_bid, sizeof(p_bid), "%s/proc/boot_id", root_a64);
    write_str(p_plat, "opi6plus\n");
    write_str(p_bid, "boot-a64-1\n");
    setenv("OSPKG_ARCH", "aarch64", 1);
    setenv("OSPKG_ABI", "aarch64-aapcs", 1);
    setenv("OSPKG_TARGET", "aarch64-clang", 1);

    char sha_fand[OSPKG_MAX_SHA256], msha_fand[OSPKG_MAX_SHA256];
    uint64_t sz_fand = 0;
    build_v2_dev_pkg(repo, "fand", "0.1.0", 1, "aarch64", "qemu-virt", "aarch64-aapcs",
                     "user", "-", "/bin/fand", "fand-a64-dev", 0755,
                     sha_fand, &sz_fand, msha_fand);
    snprintf(rows, sizeof(rows),
             "fand\t0.1.0\t1\truntime\taarch64\tqemu-virt\taarch64-aapcs\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_fand, sha_fand, sha_fand, msha_fand);
    write_dev_index_v2(repo, "local-dev-55555555", "aarch64-clang",
                       "aarch64", "qemu-virt", "aarch64-aapcs", rows);

    const char *inst_fand[] = { "--dev-repo", dev_url, "install", "fand" };
    assert(run_v2_args(root_a64, list_args, 3) == OSPKG_OK);
    assert(run_v2_args(root_a64, inst_fand, 4) == OSPKG_OK);
    char p_fand[OSPKG_MAX_PATH];
    snprintf(p_fand, sizeof(p_fand), "%s/bin/fand", root_a64);
    assert_file_eq(p_fand, "fand-a64-dev");

    /* Restore env for any subsequent tests */
    setenv("OSPKG_ARCH", "x86_64", 1);
    unsetenv("OSPKG_ABI");
    unsetenv("OSPKG_TARGET");
    ospkg_rm_rf(base);
}


/* ---- OSPKG-5: SNTP & HTTP Date clock calibration tests ---- */
static uint64_t g_test_rt_epoch = 0;
static int g_test_set_rt_calls = 0;

static int test_hook_get_rt(uint64_t *out_epoch)
{
    *out_epoch = g_test_rt_epoch;
    return 0;
}

static int test_hook_set_rt(uint64_t epoch)
{
    g_test_rt_epoch = epoch;
    g_test_set_rt_calls++;
    return 0;
}

static void put_be32_test(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)((v >> 24) & 0xffu);
    p[1] = (uint8_t)((v >> 16) & 0xffu);
    p[2] = (uint8_t)((v >> 8) & 0xffu);
    p[3] = (uint8_t)(v & 0xffu);
}

typedef struct {
    int fd;
    uint32_t ntp_tx_sec;
} mock_sntp_arg_t;

static void *mock_sntp_thread(void *arg)
{
    mock_sntp_arg_t *a = (mock_sntp_arg_t *)arg;
    uint8_t req[48];
    struct sockaddr_in peer;
    socklen_t plen = sizeof(peer);
    ssize_t n = recvfrom(a->fd, req, sizeof(req), 0,
                         (struct sockaddr *)&peer, &plen);
    if (n == 48) {
        uint8_t rep[48];
        memset(rep, 0, sizeof(rep));
        rep[0] = 0x24u; /* LI=0, VN=4, Mode=4 (Server) */
        rep[1] = 2u;    /* Stratum 2 */
        memcpy(rep + 24, req + 40, 8); /* Echo Originate Nonce */
        put_be32_test(rep + 40, a->ntp_tx_sec);
        put_be32_test(rep + 44, 0x12345678u);
        (void)sendto(a->fd, rep, sizeof(rep), 0,
                     (const struct sockaddr *)&peer, plen);
    }
    return NULL;
}

typedef struct {
    int listen_fd;
    const char *date_hdr;
} mock_http_date_arg_t;

static void *mock_http_date_thread(void *arg)
{
    mock_http_date_arg_t *a = (mock_http_date_arg_t *)arg;
    int cfd = accept(a->listen_fd, NULL, NULL);
    if (cfd >= 0) {
        char req[512];
        (void)recv(cfd, req, sizeof(req), 0);
        char resp[512];
        int len = snprintf(resp, sizeof(resp),
                           "HTTP/1.0 204 No Content\r\n"
                           "Date: %s\r\n"
                           "Connection: close\r\n\r\n",
                           a->date_hdr);
        if (len > 0) {
            (void)send(cfd, resp, (size_t)len, 0);
        }
        close(cfd);
    }
    return NULL;
}

static void test_ospkg_time_sync(void)
{
    /* 1. SNTP reply parser unit tests (RFC 4330 Era 0 & Era 1, validation) */
    uint8_t orig[8] = { 0xde, 0xad, 0xbe, 0xef, 0x11, 0x22, 0x33, 0x44 };
    uint8_t pkt[48];
    uint64_t epoch = 0;

    /* Valid Era 0: 2026-12-31T00:00:00Z = 1798675200 -> NTP sec = 1798675200 + 2208988800 = 4007664000 */
    memset(pkt, 0, sizeof(pkt));
    pkt[0] = 0x24u;
    pkt[1] = 2u;
    memcpy(pkt + 24, orig, 8);
    put_be32_test(pkt + 40, 4007664000u);
    put_be32_test(pkt + 44, 0x00000001u);
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) == 0);
    assert(epoch == 1798675200ULL);

    /* Valid Era 1 (post-2036 rollover): 2037-01-01T00:00:00Z = 2114380800
     * NTP 64-bit sec = 2114380800 + 2208988800 = 4323369600 = 2^32 + 28402304 */
    put_be32_test(pkt + 40, 28402304u);
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) == 0);
    assert(epoch == 2114380800ULL);

    /* Reject bad Mode (Mode=3 client instead of 4) */
    pkt[0] = 0x23u;
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) != 0);
    /* Reject LI=3 (unsynchronized) */
    pkt[0] = 0xe4u;
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) != 0);
    pkt[0] = 0x24u;
    /* Reject Stratum=0 (Kiss-o'-Death) */
    pkt[1] = 0u;
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) != 0);
    pkt[1] = 2u;
    /* Reject Nonce mismatch */
    pkt[24] ^= 0x01u;
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) != 0);
    memcpy(pkt + 24, orig, 8);
    /* Reject all-zero transmit timestamp */
    put_be32_test(pkt + 40, 0u);
    put_be32_test(pkt + 44, 0u);
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) != 0);
    /* Reject below FLOOR (2021-10-15T00:00:00Z = 1634256000 -> NTP = 3843244800) */
    put_be32_test(pkt + 40, 3843244800u);
    put_be32_test(pkt + 44, 1u);
    assert(ospkg_parse_sntp_reply(pkt, sizeof(pkt), orig, &epoch) != 0);

    /* 2. HTTP Date parser unit tests */
    assert(ospkg_parse_http_date("Thu, 31 Dec 2026 00:00:00 GMT", &epoch) == 0);
    assert(epoch == 1798675200ULL);
    /* Leap year 2028-02-29 accepted */
    assert(ospkg_parse_http_date("Tue, 29 Feb 2028 12:34:56 GMT", &epoch) == 0);
    assert(epoch == 1835440496ULL);
    /* Non-leap year 2026-02-29 rejected */
    assert(ospkg_parse_http_date("Sun, 29 Feb 2026 12:00:00 GMT", &epoch) != 0);
    /* Out-of-range year (2021) rejected */
    assert(ospkg_parse_http_date("Fri, 15 Oct 2021 00:00:00 GMT", &epoch) != 0);
    /* Header scanner (case-insensitive Date:) */
    const char *hdrs = "HTTP/1.1 204 No Content\r\ndate: Thu, 31 Dec 2026 00:00:00 GMT\r\n\r\n";
    assert(ospkg_parse_http_date_headers(hdrs, strlen(hdrs), &epoch) == 0);
    assert(epoch == 1798675200ULL);

    /* 3. Loopback UDP mock SNTP E2E */
    int ufd = socket(AF_INET, SOCK_DGRAM, 0);
    assert(ufd >= 0);
    struct sockaddr_in uaddr;
    memset(&uaddr, 0, sizeof(uaddr));
    uaddr.sin_family = AF_INET;
    uaddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    uaddr.sin_port = 0;
    assert(bind(ufd, (struct sockaddr *)&uaddr, sizeof(uaddr)) == 0);
    socklen_t ulen = sizeof(uaddr);
    assert(getsockname(ufd, (struct sockaddr *)&uaddr, &ulen) == 0);
    uint16_t uport = ntohs(uaddr.sin_port);

    mock_sntp_arg_t sarg = { .fd = ufd, .ntp_tx_sec = 4007664000u };
    pthread_t sth;
    assert(pthread_create(&sth, NULL, mock_sntp_thread, &sarg) == 0);

    g_test_rt_epoch = 1634256000ULL; /* 2021-10-15 */
    g_test_set_rt_calls = 0;
    ospkg_time_set_hooks(test_hook_get_rt, test_hook_set_rt);

    char ntp_env[64];
    snprintf(ntp_env, sizeof(ntp_env), "127.0.0.1:%u", (unsigned)uport);
    setenv("OSPKG_NTP_SERVER", ntp_env, 1);
    unsetenv("OSPKG_TIME_HTTP_URL");
    unsetenv("OSPKG_NO_TIME_SYNC");

    ospkg_ctx_t ctx;
    ospkg_ctx_init(&ctx, "/tmp");
    uint64_t synced = 0;
    assert(ospkg_sync_time(&ctx, NULL, &synced) == OSPKG_OK);
    assert(synced == 1798675200ULL);
    assert(g_test_rt_epoch == 1798675200ULL);
    assert(g_test_set_rt_calls == 1);
    pthread_join(sth, NULL);
    close(ufd);

    /* 4. Unreachable SNTP -> automatic Tier-2 HTTP Date fallback */
    int tfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(tfd >= 0);
    int one = 1;
    setsockopt(tfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    struct sockaddr_in taddr;
    memset(&taddr, 0, sizeof(taddr));
    taddr.sin_family = AF_INET;
    taddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    taddr.sin_port = 0;
    assert(bind(tfd, (struct sockaddr *)&taddr, sizeof(taddr)) == 0);
    assert(listen(tfd, 2) == 0);
    socklen_t tlen = sizeof(taddr);
    assert(getsockname(tfd, (struct sockaddr *)&taddr, &tlen) == 0);
    uint16_t tport = ntohs(taddr.sin_port);

    mock_http_date_arg_t harg = {
        .listen_fd = tfd,
        .date_hdr = "Tue, 29 Feb 2028 12:34:56 GMT"
    };
    pthread_t hth;
    assert(pthread_create(&hth, NULL, mock_http_date_thread, &harg) == 0);

    /* Point SNTP at an unbound/closed loopback port 1 so it fails fast or times out,
     * actually bind+close a UDP socket? No, port 1 returns ECONNREFUSED/timeout;
     * use an invalid literal host so getaddrinfo fails immediately! */
    setenv("OSPKG_NTP_SERVER", "invalid.nonexistent.local:123", 1);
    char http_env[128];
    snprintf(http_env, sizeof(http_env), "http://127.0.0.1:%u/generate_204", (unsigned)tport);
    setenv("OSPKG_TIME_HTTP_URL", http_env, 1);

    g_test_rt_epoch = 1634256000ULL;
    g_test_set_rt_calls = 0;
    assert(ospkg_sync_time(&ctx, NULL, &synced) == OSPKG_OK);
    assert(synced == 1835440496ULL);
    assert(g_test_rt_epoch == 1835440496ULL);
    assert(g_test_set_rt_calls == 1);
    pthread_join(hth, NULL);
    close(tfd);

    /* 5. ospkg_maybe_sync_clock_for_url() trigger matrix */
    /* 5a. Valid clock -> skip */
    ospkg_time_reset_auto_guard();
    g_test_rt_epoch = 1798675200ULL;
    g_test_set_rt_calls = 0;
    ospkg_maybe_sync_clock_for_url(&ctx, "https://storage.googleapis.com/os01/INDEX.v2");
    assert(g_test_set_rt_calls == 0);

    /* 5b. Bad clock + non-HTTPS URL -> skip */
    ospkg_time_reset_auto_guard();
    g_test_rt_epoch = 1634256000ULL;
    g_test_set_rt_calls = 0;
    ospkg_maybe_sync_clock_for_url(&ctx, "http://127.0.0.1:8080/INDEX.v2");
    assert(g_test_set_rt_calls == 0);

    /* 5c. Bad clock + HTTPS + ctx.no_time_sync -> skip */
    ospkg_time_reset_auto_guard();
    ctx.no_time_sync = true;
    ospkg_maybe_sync_clock_for_url(&ctx, "https://storage.googleapis.com/os01/INDEX.v2");
    assert(g_test_set_rt_calls == 0);
    ctx.no_time_sync = false;

    /* 5d. Bad clock + HTTPS + OSPKG_NO_TIME_SYNC=1 -> skip */
    ospkg_time_reset_auto_guard();
    setenv("OSPKG_NO_TIME_SYNC", "1", 1);
    ospkg_maybe_sync_clock_for_url(&ctx, "https://storage.googleapis.com/os01/INDEX.v2");
    assert(g_test_set_rt_calls == 0);
    unsetenv("OSPKG_NO_TIME_SYNC");

    /* 5e. Bad clock + HTTPS -> triggers once via mock HTTP Date server */
    tfd = socket(AF_INET, SOCK_STREAM, 0);
    assert(tfd >= 0);
    setsockopt(tfd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    taddr.sin_port = 0;
    assert(bind(tfd, (struct sockaddr *)&taddr, sizeof(taddr)) == 0);
    assert(listen(tfd, 2) == 0);
    tlen = sizeof(taddr);
    assert(getsockname(tfd, (struct sockaddr *)&taddr, &tlen) == 0);
    tport = ntohs(taddr.sin_port);
    harg.listen_fd = tfd;
    harg.date_hdr = "Thu, 31 Dec 2026 00:00:00 GMT";
    assert(pthread_create(&hth, NULL, mock_http_date_thread, &harg) == 0);
    snprintf(http_env, sizeof(http_env), "http://127.0.0.1:%u/generate_204", (unsigned)tport);
    setenv("OSPKG_TIME_HTTP_URL", http_env, 1);

    ospkg_time_reset_auto_guard();
    g_test_rt_epoch = 1634256000ULL;
    g_test_set_rt_calls = 0;
    ospkg_maybe_sync_clock_for_url(&ctx, "https://storage.googleapis.com/os01/INDEX.v2");
    assert(g_test_set_rt_calls == 1);
    assert(g_test_rt_epoch == 1798675200ULL);
    /* Second call in same process even if clock dropped again -> once-per-process guard skips */
    g_test_rt_epoch = 1634256000ULL;
    ospkg_maybe_sync_clock_for_url(&ctx, "https://storage.googleapis.com/os01/INDEX.v2");
    assert(g_test_set_rt_calls == 1);

    pthread_join(hth, NULL);
    close(tfd);

    /* Cleanup hooks and env */
    ospkg_time_set_hooks(NULL, NULL);
    ospkg_time_reset_auto_guard();
    unsetenv("OSPKG_NTP_SERVER");
    unsetenv("OSPKG_TIME_HTTP_URL");
    unsetenv("OSPKG_NO_TIME_SYNC");
}


static void build_v2_dev_pkg_ex(const char *repo_root, const char *name,
                                const char *version, int revision,
                                const char *arch, const char *platform,
                                const char *abi, const char *type,
                                const char *deps, int protected_flag,
                                int reboot_required, const char *abs_path,
                                const char *content, mode_t mode,
                                char out_sha[OSPKG_MAX_SHA256],
                                uint64_t *out_size,
                                char out_manifest_sha[OSPKG_MAX_SHA256])
{
    char obj_dir[OSPKG_MAX_PATH];
    snprintf(obj_dir, sizeof(obj_dir), "%s/objects/sha256", repo_root);
    assert(ospkg_mkdir_p(obj_dir, 0755) == 0);

    size_t clen = strlen(content);
    char file_sha[OSPKG_MAX_SHA256];
    assert(ospkg_sha256_buf(content, clen, file_sha) == 0);

    char manifest[512];
    int mlen = snprintf(manifest, sizeof(manifest), "file\t%s\t%04o\t%zu\t%s\n",
                        abs_path, (unsigned)(mode & 07777u), clen, file_sha);
    assert(mlen > 0 && (size_t)mlen < sizeof(manifest));
    assert(ospkg_sha256_buf(manifest, (size_t)mlen, out_manifest_sha) == 0);

    char pkginfo[2048];
    int plen = snprintf(
        pkginfo, sizeof(pkginfo),
        "pkg_format=2\n"
        "domain=runtime\n"
        "name=%s\n"
        "version=%s\n"
        "revision=%d\n"
        "arch=%s\n"
        "platform=%s\n"
        "abi=%s\n"
        "type=%s\n"
        "reboot_required=%d\n"
        "deps=%s\n"
        "conflicts=-\n"
        "description=essential test %s\n"
        "manifest_sha256=%s\n"
        "protected=%d\n"
        "test_only=0\n"
        "license=MIT\n"
        "license_files=-\n"
        "config_files=-\n"
        "instance_dirs=-\n"
        "services=-\n"
        "startup=-\n"
        "applets=-\n",
        name, version, revision, arch, platform, abi, type,
        reboot_required ? 1 : 0, deps, name, out_manifest_sha,
        protected_flag ? 1 : 0);
    assert(plen > 0 && (size_t)plen < sizeof(pkginfo));

    char tar_path[OSPKG_MAX_PATH], zst_path[OSPKG_MAX_PATH];
    snprintf(tar_path, sizeof(tar_path), "%s/.%s.tar", repo_root, name);
    snprintf(zst_path, sizeof(zst_path), "%s/.%s.ospkg", repo_root, name);

    FILE *tf = fopen(tar_path, "wb");
    assert(tf != NULL);
    write_tar_member_buf(tf, "PKGINFO", pkginfo, (size_t)plen, 0644);
    write_tar_member_buf(tf, "MANIFEST", manifest, (size_t)mlen, 0644);
    char rootfs_name[OSPKG_MAX_PATH];
    snprintf(rootfs_name, sizeof(rootfs_name), "rootfs%s", abs_path);
    write_tar_member_buf(tf, rootfs_name, content, clen, mode);
    uint8_t eof_blk[1024];
    memset(eof_blk, 0, sizeof(eof_blk));
    assert(fwrite(eof_blk, 1, sizeof(eof_blk), tf) == sizeof(eof_blk));
    fclose(tf);

    zstd_file(tar_path, zst_path);
    unlink(tar_path);

    struct stat st;
    assert(stat(zst_path, &st) == 0);
    *out_size = (uint64_t)st.st_size;
    assert(ospkg_sha256_file(zst_path, out_sha) == 0);

    char final_obj[OSPKG_MAX_PATH];
    snprintf(final_obj, sizeof(final_obj), "%s/%s", obj_dir, out_sha);
    assert(rename(zst_path, final_obj) == 0);
}

static void test_essential_upgrade_rollback_and_fand_unprotect(void)
{
    char base[] = "/tmp/ospkg_essential_XXXXXX";
    assert(mkdtemp(base) != NULL);

    char root[OSPKG_MAX_PATH], repo[OSPKG_MAX_PATH];
    snprintf(root, sizeof(root), "%s/root", base);
    snprintf(repo, sizeof(repo), "%s/repo", base);

    char p_proc[OSPKG_MAX_PATH], p_plat[OSPKG_MAX_PATH], p_bid[OSPKG_MAX_PATH];
    snprintf(p_proc, sizeof(p_proc), "%s/proc", root);
    assert(ospkg_mkdir_p(p_proc, 0755) == 0);
    snprintf(p_plat, sizeof(p_plat), "%s/proc/platform", root);
    snprintf(p_bid, sizeof(p_bid), "%s/proc/boot_id", root);
    write_str(p_plat, "x86_64-uefi\n");
    write_str(p_bid, "boot-ess-1\n");

    setenv("OSPKG_ARCH", "x86_64", 1);
    setenv("OSPKG_ABI", "x86_64-sysv", 1);
    setenv("OSPKG_TARGET", "x86_64-clang", 1);

    char dev_url[OSPKG_MAX_URL];
    snprintf(dev_url, sizeof(dev_url), "file://%s", repo);

    /* 1. Build v1: init (protected=1, reboot_required=1) and fand (protected=1) */
    char sha_init1[OSPKG_MAX_SHA256], msha_init1[OSPKG_MAX_SHA256];
    char sha_fand1[OSPKG_MAX_SHA256], msha_fand1[OSPKG_MAX_SHA256];
    uint64_t sz_init1 = 0, sz_fand1 = 0;
    build_v2_dev_pkg_ex(repo, "init", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                        "user", "-", 1, 1, "/bin/init", "init-v1", 0755,
                        sha_init1, &sz_init1, msha_init1);
    build_v2_dev_pkg_ex(repo, "fand", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                        "user", "-", 1, 0, "/bin/fand", "fand-v1", 0755,
                        sha_fand1, &sz_fand1, msha_fand1);

    char rows[4096];
    snprintf(rows, sizeof(rows),
             "init\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "fand\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_init1, sha_init1, sha_init1, msha_init1,
             (unsigned long long)sz_fand1, sha_fand1, sha_fand1, msha_fand1);
    write_dev_index_v2(repo, "local-ess-1", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    const char *inst_init[] = { "--dev-repo", dev_url, "install", "init" };
    const char *inst_fand[] = { "--dev-repo", dev_url, "install", "fand" };
    const char *rm_init[] = { "remove", "init" };
    const char *purge_init[] = { "purge", "init" };
    const char *rm_fand[] = { "remove", "fand" };

    /* Install fand first (no reboot_required), then init (sets reboot_pending) */
    assert(run_v2_args(root, inst_fand, 4) == OSPKG_OK);
    assert_db_disposition(root, "fand", "protected");
    assert(run_v2_args(root, rm_fand, 2) == OSPKG_ERR_IO);

    assert(run_v2_args(root, inst_init, 4) == OSPKG_OK);
    assert_db_disposition(root, "init", "protected");
    char p_init[OSPKG_MAX_PATH], p_fand[OSPKG_MAX_PATH], p_rp[OSPKG_MAX_PATH];
    snprintf(p_init, sizeof(p_init), "%s/bin/init", root);
    snprintf(p_fand, sizeof(p_fand), "%s/bin/fand", root);
    snprintf(p_rp, sizeof(p_rp), "%s/var/lib/pkg/state/reboot_pending", root);
    assert_file_eq(p_init, "init-v1");
    assert(file_exists(p_rp));

    /* Simulate reboot so next upgrade transaction is allowed */
    write_str(p_bid, "boot-ess-2\n");
    const char *rec_args[] = { "recover" };
    assert(run_v2_args(root, rec_args, 1) == OSPKG_OK);
    assert(!file_exists(p_rp));

    /* Essential init unconditionally refuses remove and purge */
    assert(run_v2_args(root, rm_init, 2) == OSPKG_ERR_IO);
    assert(run_v2_args(root, purge_init, 2) == OSPKG_ERR_IO);
    assert_file_eq(p_init, "init-v1");

    /* 2. Build v2: init (rev 2, protected=1, reboot_required=1), fand (rev 2, protected=0) */
    char sha_init2[OSPKG_MAX_SHA256], msha_init2[OSPKG_MAX_SHA256];
    char sha_fand2[OSPKG_MAX_SHA256], msha_fand2[OSPKG_MAX_SHA256];
    uint64_t sz_init2 = 0, sz_fand2 = 0;
    build_v2_dev_pkg_ex(repo, "init", "0.1.0", 2, "x86_64", "any", "x86_64-sysv",
                        "user", "-", 1, 1, "/bin/init", "init-v2", 0755,
                        sha_init2, &sz_init2, msha_init2);
    build_v2_dev_pkg_ex(repo, "fand", "0.1.0", 2, "x86_64", "any", "x86_64-sysv",
                        "user", "-", 0, 0, "/bin/fand", "fand-v2", 0755,
                        sha_fand2, &sz_fand2, msha_fand2);

    snprintf(rows, sizeof(rows),
             "init\t0.1.0\t2\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "fand\t0.1.0\t2\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_init2, sha_init2, sha_init2, msha_init2,
             (unsigned long long)sz_fand2, sha_fand2, sha_fand2, msha_fand2);
    write_dev_index_v2(repo, "local-ess-2", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    /* Online atomic upgrade of essential init + unprotecting fand in one batch */
    const char *upg_all[] = { "--dev-repo", dev_url, "upgrade" };
    assert(run_v2_args(root, upg_all, 3) == OSPKG_OK);
    assert_file_eq(p_init, "init-v2");
    assert_db_disposition(root, "init", "protected");
    assert(file_exists(p_rp));
    assert_file_eq(p_fand, "fand-v2");
    assert_db_disposition(root, "fand", "explicit");

    /* Online atomic rollback of essential init restores v1; reboot still pending until boot_id changes */
    const char *rb_init[] = { "rollback", "init" };
    assert(run_v2_args(root, rb_init, 2) == OSPKG_OK);
    assert_file_eq(p_init, "init-v1");
    assert_db_disposition(root, "init", "protected");
    assert(file_exists(p_rp));
    write_str(p_bid, "boot-ess-3\n");
    assert(run_v2_args(root, rec_args, 1) == OSPKG_OK);
    assert(!file_exists(p_rp));

    /* Now that fand transitioned protected -> explicit, remove fand succeeds! */
    assert(run_v2_args(root, rm_fand, 2) == OSPKG_OK);
    assert(!file_exists(p_fand));

    setenv("OSPKG_ARCH", "x86_64", 1);
    unsetenv("OSPKG_ABI");
    unsetenv("OSPKG_TARGET");
    ospkg_rm_rf(base);
}

static void build_v2_dev_pkg_meta(const char *repo_root, const char *name,
                                  const char *version, int revision,
                                  const char *arch, const char *platform,
                                  const char *abi, const char *type,
                                  const char *deps, int protected_flag,
                                  int reboot_required,
                                  const char *startup_val,
                                  const char *applets_val,
                                  const char *abs_path,
                                  const char *content, mode_t mode,
                                  char out_sha[OSPKG_MAX_SHA256],
                                  uint64_t *out_size,
                                  char out_manifest_sha[OSPKG_MAX_SHA256])
{
    char obj_dir[OSPKG_MAX_PATH];
    snprintf(obj_dir, sizeof(obj_dir), "%s/objects/sha256", repo_root);
    assert(ospkg_mkdir_p(obj_dir, 0755) == 0);

    size_t clen = strlen(content);
    char fsha[OSPKG_MAX_SHA256];
    assert(ospkg_sha256_buf(content, clen, fsha) == 0);

    char manifest[512];
    int mlen = snprintf(manifest, sizeof(manifest),
                        "file\t%s\t%04o\t%zu\t%s\n",
                        abs_path, (unsigned)(mode & 07777u), clen, fsha);
    assert(mlen > 0 && (size_t)mlen < sizeof(manifest));
    assert(ospkg_sha256_buf(manifest, (size_t)mlen, out_manifest_sha) == 0);

    char pkginfo[2048];
    int plen = snprintf(
        pkginfo, sizeof(pkginfo),
        "pkg_format=2\n"
        "domain=runtime\n"
        "name=%s\n"
        "version=%s\n"
        "revision=%d\n"
        "arch=%s\n"
        "platform=%s\n"
        "abi=%s\n"
        "type=%s\n"
        "reboot_required=%d\n"
        "deps=%s\n"
        "conflicts=-\n"
        "description=bootstrap test %s\n"
        "manifest_sha256=%s\n"
        "protected=%d\n"
        "test_only=0\n"
        "license=MIT\n"
        "license_files=-\n"
        "config_files=-\n"
        "instance_dirs=-\n"
        "services=-\n"
        "startup=%s\n"
        "applets=%s\n",
        name, version, revision, arch, platform, abi, type,
        reboot_required ? 1 : 0, deps, name, out_manifest_sha,
        protected_flag ? 1 : 0,
        startup_val ? startup_val : "-",
        applets_val ? applets_val : "-");
    assert(plen > 0 && (size_t)plen < sizeof(pkginfo));

    char tar_path[OSPKG_MAX_PATH], zst_path[OSPKG_MAX_PATH];
    snprintf(tar_path, sizeof(tar_path), "%s/.%s.tar", repo_root, name);
    snprintf(zst_path, sizeof(zst_path), "%s/.%s.ospkg", repo_root, name);

    FILE *tf = fopen(tar_path, "wb");
    assert(tf != NULL);
    write_tar_member_buf(tf, "PKGINFO", pkginfo, (size_t)plen, 0644);
    write_tar_member_buf(tf, "MANIFEST", manifest, (size_t)mlen, 0644);
    char rootfs_name[OSPKG_MAX_PATH];
    snprintf(rootfs_name, sizeof(rootfs_name), "rootfs%s", abs_path);
    write_tar_member_buf(tf, rootfs_name, content, clen, mode);
    uint8_t eof_blk[1024];
    memset(eof_blk, 0, sizeof(eof_blk));
    assert(fwrite(eof_blk, 1, sizeof(eof_blk), tf) == sizeof(eof_blk));
    fclose(tf);

    zstd_file(tar_path, zst_path);
    unlink(tar_path);

    struct stat st;
    assert(stat(zst_path, &st) == 0);
    *out_size = (uint64_t)st.st_size;
    assert(ospkg_sha256_file(zst_path, out_sha) == 0);

    char final_obj[OSPKG_MAX_PATH];
    snprintf(final_obj, sizeof(final_obj), "%s/%s", obj_dir, out_sha);
    assert(rename(zst_path, final_obj) == 0);
}

static void test_ospkg_bootstrap_and_sync_system(void)
{
    char base[] = "/tmp/ospkg_bootstrap_XXXXXX";
    assert(mkdtemp(base) != NULL);

    char root[OSPKG_MAX_PATH], repo[OSPKG_MAX_PATH];
    snprintf(root, sizeof(root), "%s/empty_root", base);
    snprintf(repo, sizeof(repo), "%s/repo", base);
    assert(ospkg_mkdir_p(root, 0755) == 0);

    /* Verify --repo-conf override works when <root>/etc/ospkg/repo.conf is absent */
    char ext_conf[OSPKG_MAX_PATH];
    snprintf(ext_conf, sizeof(ext_conf), "%s/external_repo.conf", base);
    write_str(ext_conf, "url=https://packages.example.invalid/os01\nchannel=testing\n");
    {
        ospkg_ctx_t c;
        ospkg_ctx_init(&c, root);
        assert(!c.has_platform);
        assert(ospkg_is_offline_root(&c));
        assert(ospkg_repo_conf_exists(&c) == 0);
        snprintf(c.repo_conf_override, sizeof(c.repo_conf_override), "%s", ext_conf);
        assert(ospkg_repo_conf_exists(&c) == 1);
        char url[OSPKG_MAX_URL], ch[16];
        assert(ospkg_load_repo_conf(&c, url, sizeof(url), ch, sizeof(ch)) == 0);
        assert(strcmp(url, "https://packages.example.invalid/os01") == 0);
        assert(strcmp(ch, "testing") == 0);
    }

    setenv("OSPKG_ARCH", "x86_64", 1);
    setenv("OSPKG_ABI", "x86_64-sysv", 1);
    setenv("OSPKG_TARGET", "x86_64-clang", 1);

    char sha_init[OSPKG_MAX_SHA256], msha_init[OSPKG_MAX_SHA256];
    char sha_bb[OSPKG_MAX_SHA256], msha_bb[OSPKG_MAX_SHA256];
    char sha_db[OSPKG_MAX_SHA256], msha_db[OSPKG_MAX_SHA256];
    char sha_cu[OSPKG_MAX_SHA256], msha_cu[OSPKG_MAX_SHA256];
    char sha_con[OSPKG_MAX_SHA256], msha_con[OSPKG_MAX_SHA256];
    uint64_t sz_init = 0, sz_bb = 0, sz_db = 0, sz_cu = 0, sz_con = 0;

    build_v2_dev_pkg_meta(repo, "init", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                          "user", "-", 1, 1, "-", "-", "/bin/init", "init-bin", 0755,
                          sha_init, &sz_init, msha_init);
    build_v2_dev_pkg_meta(repo, "busybox", "1.36.1", 1, "x86_64", "any", "x86_64-sysv",
                          "user", "-", 0, 0, "-", "sh,ls,cat", "/bin/busybox", "bb-bin", 0755,
                          sha_bb, &sz_bb, msha_bb);
    build_v2_dev_pkg_meta(repo, "dropbear", "2024.85.0", 1, "x86_64", "any", "x86_64-sysv",
                          "user", "-", 0, 0,
                          "dropbear:respawn:/bin/dropbear -F -p 0.0.0.0:22", "-",
                          "/bin/dropbear", "db-bin", 0755,
                          sha_db, &sz_db, msha_db);
    build_v2_dev_pkg_meta(repo, "coreutils", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                          "user", "-", 0, 0, "-", "-", "/bin/ls", "native-ls", 0755,
                          sha_cu, &sz_cu, msha_cu);
    build_v2_dev_pkg_meta(repo, "console", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                          "user", "-", 0, 0, "tty1:respawn:/bin/console", "-",
                          "/bin/console", "con-bin", 0755,
                          sha_con, &sz_con, msha_con);

    char rows[4096];
    snprintf(rows, sizeof(rows),
             "init\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "busybox\t1.36.1\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "dropbear\t2024.85.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "coreutils\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "console\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_init, sha_init, sha_init, msha_init,
             (unsigned long long)sz_bb, sha_bb, sha_bb, msha_bb,
             (unsigned long long)sz_db, sha_db, sha_db, msha_db,
             (unsigned long long)sz_cu, sha_cu, sha_cu, msha_cu,
             (unsigned long long)sz_con, sha_con, sha_con, msha_con);
    write_dev_index_v2(repo, "local-boot-1", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    char dev_url[OSPKG_MAX_URL];
    snprintf(dev_url, sizeof(dev_url), "file://%s", repo);

    /* 1. Empty --root bootstrap with --platform x86_64-uefi */
    const char *inst1[] = {
        "--platform", "x86_64-uefi", "--dev-repo", dev_url,
        "install", "init", "busybox", "dropbear"
    };
    assert(run_v2_args(root, inst1, 8) == OSPKG_OK);

    /* Verify offline root did NOT write reboot_pending */
    char p_rp[OSPKG_MAX_PATH];
    snprintf(p_rp, sizeof(p_rp), "%s/var/lib/pkg/state/reboot_pending", root);
    assert(!file_exists(p_rp));

    /* Verify installed.db v2 header filled cleanly */
    {
        ospkg_ctx_t ctx;
        ospkg_ctx_init(&ctx, root);
        ospkg_db_t db;
        assert(ospkg_db_load(&ctx, &db) == 0);
        assert(db.format == 2);
        assert(strcmp(db.arch, "x86_64") == 0);
        assert(strcmp(db.platform, "x86_64-uefi") == 0);
        assert(strcmp(db.abi, "x86_64-sysv") == 0);
        assert(strcmp(db.target, "x86_64-clang") == 0);
        ospkg_db_free(&db);
    }

    /* Verify ospkg no longer synthesizes /etc/inittab (init reads /etc/inittab.d/) */
    char p_inittab[OSPKG_MAX_PATH];
    snprintf(p_inittab, sizeof(p_inittab), "%s/etc/inittab", root);
    assert(!file_exists(p_inittab));

    /* Verify busybox applet symlinks */
    char p_sh[OSPKG_MAX_PATH], p_ls[OSPKG_MAX_PATH], p_cat[OSPKG_MAX_PATH];
    snprintf(p_sh, sizeof(p_sh), "%s/bin/sh", root);
    snprintf(p_ls, sizeof(p_ls), "%s/bin/ls", root);
    snprintf(p_cat, sizeof(p_cat), "%s/bin/cat", root);
    struct stat st;
    assert(lstat(p_sh, &st) == 0 && S_ISLNK(st.st_mode));
    assert(lstat(p_ls, &st) == 0 && S_ISLNK(st.st_mode));
    assert(lstat(p_cat, &st) == 0 && S_ISLNK(st.st_mode));

    /* Verify ospkg verify passes */
    const char *ver_args[] = { "verify" };
    assert(run_v2_args(root, ver_args, 1) == OSPKG_OK);

    /* 2. Native shadowing (/bin/ls) does not synthesize /etc/inittab */
    const char *inst2[] = {
        "--platform", "x86_64-uefi", "--dev-repo", dev_url,
        "install", "coreutils", "console"
    };
    assert(run_v2_args(root, inst2, 7) == OSPKG_OK);
    assert(lstat(p_ls, &st) == 0 && S_ISREG(st.st_mode));
    assert(!file_exists(p_inittab));
    assert(run_v2_args(root, ver_args, 1) == OSPKG_OK);

    /* 3. Removing coreutils restores /bin/ls -> busybox */
    const char *rm_cu[] = { "remove", "coreutils" };
    const char *rm_db[] = { "remove", "dropbear" };
    assert(run_v2_args(root, rm_cu, 2) == OSPKG_OK);
    assert(lstat(p_ls, &st) == 0 && S_ISLNK(st.st_mode));
    assert(run_v2_args(root, rm_db, 2) == OSPKG_OK);
    assert(!file_exists(p_inittab));
    assert(run_v2_args(root, ver_args, 1) == OSPKG_OK);

    /* 4. Legacy /var/lib/pkg/system.list dual-path fallback + retired sync-system rejected */
    char p_sys_new[OSPKG_MAX_PATH], p_sys_leg[OSPKG_MAX_PATH];
    snprintf(p_sys_new, sizeof(p_sys_new), "%s/var/lib/pkg/files/system.list", root);
    snprintf(p_sys_leg, sizeof(p_sys_leg), "%s/var/lib/pkg/system.list", root);
    assert(rename(p_sys_new, p_sys_leg) == 0);
    assert(!file_exists(p_sys_new));
    assert(run_v2_args(root, ver_args, 1) == OSPKG_OK);

    const char *sync_args[] = { "sync-system" };
    assert(run_v2_args(root, sync_args, 1) != OSPKG_OK);
    assert(!file_exists(p_inittab));


    setenv("OSPKG_ARCH", "x86_64", 1);
    unsetenv("OSPKG_ABI");
    unsetenv("OSPKG_TARGET");
    ospkg_rm_rf(base);
}

/* ---- Progress output and -q/--quiet ---- */

static int count_erase_sequences(const char *s)
{
    int n = 0;
    for (const char *p = s; *p; p++) {
        if (*p != '\r') continue;
        const char *q = p + 1;
        while (*q == ' ') q++;
        if (q > p + 1 && *q == '\r') n++;
    }
    return n;
}

static int count_substr(const char *haystack, const char *needle)
{
    int n = 0;
    size_t nl = strlen(needle);
    const char *p = haystack;
    while ((p = strstr(p, needle)) != NULL) {
        n++;
        p += nl;
    }
    return n;
}

static int capture_stderr_begin(FILE **tmp)
{
    fflush(stderr);
    int saved = dup(STDERR_FILENO);
    assert(saved >= 0);
    *tmp = tmpfile();
    assert(*tmp != NULL);
    assert(dup2(fileno(*tmp), STDERR_FILENO) >= 0);
    return saved;
}

static char *capture_stderr_end(int saved, FILE *tmp, size_t *out_len)
{
    fflush(stderr);
    assert(dup2(saved, STDERR_FILENO) >= 0);
    close(saved);
    assert(fseek(tmp, 0, SEEK_END) == 0);
    long sz = ftell(tmp);
    assert(sz >= 0);
    assert(fseek(tmp, 0, SEEK_SET) == 0);
    char *buf = (char *)malloc((size_t)sz + 1);
    assert(buf != NULL);
    if (sz > 0) assert(fread(buf, 1, (size_t)sz, tmp) == (size_t)sz);
    buf[sz] = '\0';
    fclose(tmp);
    *out_len = (size_t)sz;
    return buf;
}

static void test_ospkg_progress(void)
{
    FILE *tmp = NULL;
    size_t len = 0;
    char *out = NULL;

    /* 1. Forced-enabled rendering: stage label, byte bar, work bar, throttling. */
    ospkg_progress_test_force(true);
    int saved = capture_stderr_begin(&tmp);
    ospkg_progress_init(false);
    assert(ospkg_progress_enabled());
    ospkg_progress_stage("checking demo");
    ospkg_progress_download_begin("downloading demo", 100);
    ospkg_progress_download_update(0);
    ospkg_progress_download_update(25);
    ospkg_progress_download_update(50);
    ospkg_progress_download_update(50); /* unchanged percentage -> throttled */
    ospkg_progress_download_update(100);
    ospkg_progress_work("installing demo", 1, 4);
    ospkg_progress_work("installing demo", 4, 4);
    ospkg_progress_clear();
    out = capture_stderr_end(saved, tmp, &len);
    assert(len > 0);
    assert(strstr(out, "checking demo") != NULL);
    assert(strstr(out, "downloading demo") != NULL);
    assert(strstr(out, "25%") != NULL);
    assert(strstr(out, "50%") != NULL);
    assert(strstr(out, "100%") != NULL);
    assert(strstr(out, "installing demo") != NULL);
    assert(strstr(out, "\r") != NULL);
    assert(count_substr(out, " 50%") == 1);
    free(out);

    /* 1b. download_begin shows its stage immediately, before any byte update. */
    ospkg_progress_test_force(true);
    saved = capture_stderr_begin(&tmp);
    ospkg_progress_init(false);
    ospkg_progress_download_begin("waiting demo", 100);
    ospkg_progress_clear();
    out = capture_stderr_end(saved, tmp, &len);
    assert(len > 0);
    assert(strstr(out, "waiting demo") != NULL);
    free(out);

    /* 2. -q/--quiet disables progress even when enabled by the TTY override. */
    ospkg_progress_test_force(true);
    saved = capture_stderr_begin(&tmp);
    ospkg_progress_init(true);
    assert(!ospkg_progress_enabled());
    ospkg_progress_stage("hidden stage");
    ospkg_progress_download_begin("hidden download", 10);
    ospkg_progress_download_update(5);
    ospkg_progress_work("hidden work", 1, 2);
    ospkg_progress_clear();
    out = capture_stderr_end(saved, tmp, &len);
    assert(len == 0);
    free(out);

    /* 3. Without TTY override, a non-TTY stderr disables progress. */
    ospkg_progress_test_clear_force();
    saved = capture_stderr_begin(&tmp);
    ospkg_progress_init(false);
    assert(!ospkg_progress_enabled());
    ospkg_progress_stage("non tty stage");
    ospkg_progress_clear();
    out = capture_stderr_end(saved, tmp, &len);
    assert(len == 0);
    free(out);

    /* 4. Usage documents -q/--quiet. */
    ospkg_progress_test_clear_force();
    saved = capture_stderr_begin(&tmp);
    const char *help_args[] = { "--help" };
    assert(run_ospkg_args_v2(NULL, help_args, 1) == OSPKG_OK);
    out = capture_stderr_end(saved, tmp, &len);
    assert(strstr(out, "-q") != NULL);
    assert(strstr(out, "--quiet") != NULL);
    free(out);
}

static void test_ospkg_progress_cli(void)
{
    setenv("OSPKG_ARCH", "x86_64", 1);
    char valid_dir[OSPKG_MAX_PATH];
    snprintf(valid_dir, sizeof(valid_dir), "%s/valid", OSPKG_FIXTURE_DIR);
    const char *inst_args[] = { "--local-repo", valid_dir, "install", "app" };
    const char *quiet_args[] = { "-q", "--local-repo", valid_dir, "install", "app" };
    const char *quiet_long_args[] = { "--quiet", "--local-repo", valid_dir, "list" };
    FILE *tmp = NULL;
    size_t len = 0;
    char *out = NULL;

    /* 1. With progress active, install emits dynamic progress lines. */
    char root[OSPKG_MAX_PATH];
    make_v2_root(root, sizeof(root));
    ospkg_progress_test_force(true);
    int saved = capture_stderr_begin(&tmp);
    assert(run_ospkg_args_v2(root, inst_args, 4) == OSPKG_OK);
    out = capture_stderr_end(saved, tmp, &len);
    assert(len > 0);
    assert(strstr(out, "\r") != NULL);
    assert(strstr(out, "app") != NULL);
    /* Only the per-package result boundaries (app pulls libfoo) may erase
     * the line; intermediate phase changes must overwrite it in place. */
    assert(count_erase_sequences(out) <= 2);
    free(out);

    /* remove also reports progress through the same display. */
    const char *rm_args[] = { "--local-repo", valid_dir, "remove", "app" };
    ospkg_progress_test_force(true);
    saved = capture_stderr_begin(&tmp);
    assert(run_ospkg_args_v2(root, rm_args, 4) == OSPKG_OK);
    out = capture_stderr_end(saved, tmp, &len);
    assert(len > 0);
    assert(strstr(out, "removing app") != NULL);
    free(out);
    ospkg_rm_rf(root);

    /* 2. -q suppresses progress while command still succeeds. */
    make_v2_root(root, sizeof(root));
    ospkg_progress_test_force(true);
    saved = capture_stderr_begin(&tmp);
    assert(run_ospkg_args_v2(root, quiet_args, 5) == OSPKG_OK);
    out = capture_stderr_end(saved, tmp, &len);
    assert(len == 0);
    free(out);

    /* 3. --quiet accepted for read-only commands too. */
    ospkg_progress_test_force(true);
    saved = capture_stderr_begin(&tmp);
    assert(run_ospkg_args_v2(root, quiet_long_args, 4) == OSPKG_OK);
    out = capture_stderr_end(saved, tmp, &len);
    assert(len == 0);
    free(out);

    ospkg_rm_rf(root);

    /* 4. Non-TTY default: no progress bytes without any override. */
    make_v2_root(root, sizeof(root));
    ospkg_progress_test_clear_force();
    saved = capture_stderr_begin(&tmp);
    assert(run_ospkg_args_v2(root, inst_args, 4) == OSPKG_OK);
    out = capture_stderr_end(saved, tmp, &len);
    assert(len == 0);
    free(out);
    ospkg_rm_rf(root);

    setenv("OSPKG_ARCH", "x86_64", 1);
}

HOST_CASE(ospkg, test_zstd_lz4_roundtrip, NULL, test_zstd_lz4_roundtrip, NULL)
HOST_CASE(ospkg, test_codec_stream, NULL, test_codec_stream, NULL)
HOST_CASE(ospkg, test_semver, NULL, test_semver, NULL)
HOST_CASE(ospkg, test_index_parsing, NULL, test_index_parsing, NULL)
HOST_CASE(ospkg, test_topo_sort, NULL, test_topo_sort, NULL)
HOST_CASE(ospkg, test_pkginfo_and_ustar_security, NULL, test_pkginfo_and_ustar_security, NULL)
HOST_CASE(ospkg, test_v2_fixture_and_lifecycle, NULL, test_v2_fixture_and_lifecycle, NULL)
HOST_CASE(ospkg, test_v2_lifecycle, NULL, test_v2_lifecycle, NULL)
HOST_CASE(ospkg, test_v2_sqlite3_scenarios, NULL, test_v2_sqlite3_scenarios, NULL)
HOST_CASE(ospkg, test_v2_recovery_boundaries, NULL, test_v2_recovery_boundaries, NULL)
HOST_CASE(ospkg, test_ospkg_txn, NULL, test_ospkg_txn, NULL)
HOST_CASE(ospkg, test_lock_error_messages, NULL, test_lock_error_messages, NULL)
HOST_CASE(ospkg, test_dev_repo, NULL, test_dev_repo, NULL)
HOST_CASE(ospkg, test_ospkg_time_sync, NULL, test_ospkg_time_sync, NULL)
HOST_CASE(ospkg, test_essential_upgrade_rollback_and_fand_unprotect, NULL, test_essential_upgrade_rollback_and_fand_unprotect, NULL)
HOST_CASE(ospkg, test_ospkg_bootstrap_and_sync_system, NULL, test_ospkg_bootstrap_and_sync_system, NULL)
HOST_CASE(ospkg, test_ospkg_progress, NULL, test_ospkg_progress, NULL)

static void test_dry_run_two_tier_preview(void)
{
    char base[OSPKG_MAX_PATH];
    snprintf(base, sizeof(base), "/tmp/ospkg_dryrun_test_%d", (int)getpid());
    ospkg_rm_rf(base);
    assert(ospkg_mkdir_p(base, 0755) == 0);

    char root[OSPKG_MAX_PATH], repo[OSPKG_MAX_PATH];
    snprintf(root, sizeof(root), "%s/root", base);
    snprintf(repo, sizeof(repo), "%s/repo", base);
    assert(ospkg_mkdir_p(root, 0755) == 0);
    assert(ospkg_mkdir_p(repo, 0755) == 0);

    char p_proc[OSPKG_MAX_PATH], p_plat[OSPKG_MAX_PATH], p_bid[OSPKG_MAX_PATH];
    snprintf(p_proc, sizeof(p_proc), "%s/proc", root);
    assert(ospkg_mkdir_p(p_proc, 0755) == 0);
    snprintf(p_plat, sizeof(p_plat), "%s/proc/platform", root);
    snprintf(p_bid, sizeof(p_bid), "%s/proc/boot_id", root);
    write_str(p_plat, "x86_64-uefi\n");
    write_str(p_bid, "boot-dryrun-1\n");

    setenv("OSPKG_ARCH", "x86_64", 1);
    unsetenv("OSPKG_ABI");
    unsetenv("OSPKG_TARGET");

    char dev_url[OSPKG_MAX_PATH + 16];
    snprintf(dev_url, sizeof(dev_url), "file://%s", repo);

    /* Build app v0.1.0 rev 1 and install it (caches archive v0.1.0) */
    char sha1[OSPKG_MAX_SHA256], msha1[OSPKG_MAX_SHA256];
    uint64_t sz1 = 0;
    build_v2_dev_pkg(repo, "app", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "user", "-", "/bin/app", "app-v1", 0755,
                     sha1, &sz1, msha1);
    char rows[2048];
    snprintf(rows, sizeof(rows),
             "app\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz1, sha1, sha1, msha1);
    write_dev_index_v2(repo, "local-dev-dry1", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    /* 1. Uncached package: --dry-run install succeeds with index-level preview */
    const char *upd_args[] = { "--dev-repo", dev_url, "update" };
    assert(run_v2_args(root, upd_args, 3) == OSPKG_OK);
    const char *dry_inst[] = { "--dev-repo", dev_url, "--dry-run", "install", "app" };
    assert(run_v2_args(root, dry_inst, 5) == OSPKG_OK);
    char p_app[OSPKG_MAX_PATH];
    snprintf(p_app, sizeof(p_app), "%s/bin/app", root);
    struct stat st;
    assert(stat(p_app, &st) != 0);

    /* Actually install v1 so cache has app-0.1.0.ospkg */
    const char *real_inst[] = { "--dev-repo", dev_url, "install", "app" };
    assert(run_v2_args(root, real_inst, 4) == OSPKG_OK);
    assert_file_eq(p_app, "app-v1");

    /* 2. Rebuild app with SAME version 0.1.0 but NEW bytes -> stale cache!
     *    --dry-run upgrade MUST succeed via index-level fallback (NOT SHA-256 mismatch). */
    char sha2[OSPKG_MAX_SHA256], msha2[OSPKG_MAX_SHA256];
    uint64_t sz2 = 0;
    build_v2_dev_pkg(repo, "app", "0.1.0", 1, "x86_64", "any", "x86_64-sysv",
                     "user", "-", "/bin/app", "app-v2-rebuilt-same-ver", 0755,
                     sha2, &sz2, msha2);
    snprintf(rows, sizeof(rows),
             "app\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tuser\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz2, sha2, sha2, msha2);
    write_dev_index_v2(repo, "local-dev-dry2", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    const char *dry_upg[] = { "--dev-repo", dev_url, "--dry-run", "upgrade", "app" };
    assert(run_v2_args(root, dry_upg, 5) == OSPKG_OK);
    /* Still v1 on disk */
    assert_file_eq(p_app, "app-v1");

    /* 3. Fresh cache: seed exact v2 bytes into cache -> full archive-level dry-run succeeds */
    char src_obj[OSPKG_MAX_PATH], dst_cache[OSPKG_MAX_PATH];
    snprintf(src_obj, sizeof(src_obj), "%s/objects/sha256/%s", repo, sha2);
    snprintf(dst_cache, sizeof(dst_cache), "%s/var/lib/pkg/cache/app-0.1.0.ospkg", root);
    FILE *fin = fopen(src_obj, "rb");
    FILE *fout = fopen(dst_cache, "wb");
    assert(fin && fout);
    char buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), fin)) > 0) {
        assert(fwrite(buf, 1, n, fout) == n);
    }
    fclose(fin);
    fclose(fout);
    assert(run_v2_args(root, dry_upg, 5) == OSPKG_OK);
    assert_file_eq(p_app, "app-v1");

    ospkg_rm_rf(base);
}

HOST_CASE(ospkg, test_ospkg_progress_cli, NULL, test_ospkg_progress_cli, NULL)

static void build_v2_replaces_pkg(const char *repo_root, const char *name,
                                  const char *version, int revision,
                                  const char *deps, const char *replaces,
                                  int protected_flag,
                                  const char *path1, const char *content1,
                                  const char *path2, const char *content2,
                                  char out_sha[OSPKG_MAX_SHA256],
                                  uint64_t *out_size,
                                  char out_manifest_sha[OSPKG_MAX_SHA256])
{
    char obj_dir[OSPKG_MAX_PATH];
    snprintf(obj_dir, sizeof(obj_dir), "%s/objects/sha256", repo_root);
    assert(ospkg_mkdir_p(obj_dir, 0755) == 0);

    char manifest[1024];
    size_t c1len = strlen(content1);
    char sha1[OSPKG_MAX_SHA256];
    assert(ospkg_sha256_buf(content1, c1len, sha1) == 0);
    int mlen = 0;
    if (path2 && content2) {
        size_t c2len = strlen(content2);
        char sha2[OSPKG_MAX_SHA256];
        assert(ospkg_sha256_buf(content2, c2len, sha2) == 0);
        mlen = snprintf(manifest, sizeof(manifest),
                        "file\t%s\t0755\t%zu\t%s\n"
                        "file\t%s\t0755\t%zu\t%s\n",
                        path1, c1len, sha1, path2, c2len, sha2);
    } else {
        mlen = snprintf(manifest, sizeof(manifest),
                        "file\t%s\t0755\t%zu\t%s\n",
                        path1, c1len, sha1);
    }
    assert(mlen > 0 && (size_t)mlen < sizeof(manifest));
    assert(ospkg_sha256_buf(manifest, (size_t)mlen, out_manifest_sha) == 0);

    char rep_line[256] = "";
    if (replaces && replaces[0]) {
        snprintf(rep_line, sizeof(rep_line), "replaces=%s\n", replaces);
    }
    char pkginfo[2048];
    int plen = snprintf(
        pkginfo, sizeof(pkginfo),
        "pkg_format=2\n"
        "domain=runtime\n"
        "name=%s\n"
        "version=%s\n"
        "revision=%d\n"
        "arch=x86_64\n"
        "platform=any\n"
        "abi=x86_64-sysv\n"
        "type=lib\n"
        "reboot_required=0\n"
        "deps=%s\n"
        "conflicts=-\n"
        "description=replaces test %s\n"
        "manifest_sha256=%s\n"
        "protected=%d\n"
        "test_only=0\n"
        "license=MIT\n"
        "license_files=-\n"
        "config_files=-\n"
        "instance_dirs=-\n"
        "services=-\n"
        "startup=-\n"
        "applets=-\n"
        "%s",
        name, version, revision, deps, name, out_manifest_sha,
        protected_flag ? 1 : 0, rep_line);
    assert(plen > 0 && (size_t)plen < sizeof(pkginfo));

    char tar_path[OSPKG_MAX_PATH], zst_path[OSPKG_MAX_PATH];
    snprintf(tar_path, sizeof(tar_path), "%s/.%s.tar", repo_root, name);
    snprintf(zst_path, sizeof(zst_path), "%s/.%s.ospkg", repo_root, name);

    FILE *tf = fopen(tar_path, "wb");
    assert(tf != NULL);
    write_tar_member_buf(tf, "PKGINFO", pkginfo, (size_t)plen, 0644);
    write_tar_member_buf(tf, "MANIFEST", manifest, (size_t)mlen, 0644);
    char rname[OSPKG_MAX_PATH];
    snprintf(rname, sizeof(rname), "rootfs%s", path1);
    write_tar_member_buf(tf, rname, content1, c1len, 0755);
    if (path2 && content2) {
        snprintf(rname, sizeof(rname), "rootfs%s", path2);
        write_tar_member_buf(tf, rname, content2, strlen(content2), 0755);
    }
    uint8_t eof_blk[1024];
    memset(eof_blk, 0, sizeof(eof_blk));
    assert(fwrite(eof_blk, 1, sizeof(eof_blk), tf) == sizeof(eof_blk));
    fclose(tf);

    zstd_file(tar_path, zst_path);
    unlink(tar_path);

    struct stat st;
    assert(stat(zst_path, &st) == 0);
    *out_size = (uint64_t)st.st_size;
    assert(ospkg_sha256_file(zst_path, out_sha) == 0);

    char final_obj[OSPKG_MAX_PATH];
    snprintf(final_obj, sizeof(final_obj), "%s/objects/sha256/%s", repo_root, out_sha);
    assert(rename(zst_path, final_obj) == 0);
}

static void test_replaces_migration_and_recovery(void)
{
    char base[OSPKG_MAX_PATH];
    snprintf(base, sizeof(base), "/tmp/ospkg_replaces_test_%d", (int)getpid());
    ospkg_rm_rf(base);
    assert(ospkg_mkdir_p(base, 0755) == 0);

    char root[OSPKG_MAX_PATH], repo[OSPKG_MAX_PATH];
    snprintf(root, sizeof(root), "%s/root", base);
    snprintf(repo, sizeof(repo), "%s/repo", base);
    assert(ospkg_mkdir_p(root, 0755) == 0);
    assert(ospkg_mkdir_p(repo, 0755) == 0);

    char p_proc[OSPKG_MAX_PATH], p_plat[OSPKG_MAX_PATH], p_bid[OSPKG_MAX_PATH];
    snprintf(p_proc, sizeof(p_proc), "%s/proc", root);
    assert(ospkg_mkdir_p(p_proc, 0755) == 0);
    snprintf(p_plat, sizeof(p_plat), "%s/proc/platform", root);
    snprintf(p_bid, sizeof(p_bid), "%s/proc/boot_id", root);
    write_str(p_plat, "x86_64-uefi\n");
    write_str(p_bid, "boot-rep-1\n");

    setenv("OSPKG_ARCH", "x86_64", 1);
    unsetenv("OSPKG_ABI");
    unsetenv("OSPKG_TARGET");

    char dev_url[OSPKG_MAX_PATH + 16];
    snprintf(dev_url, sizeof(dev_url), "file://%s", repo);

    /* 1. 1->N split: libgui owns /lib/libgfx.so + /lib/libgui-extra.so.
     *    libgfx + gui-libs both declare replaces=libgui; gui-libs depends on libgfx. */
    char sha_gui[OSPKG_MAX_SHA256], msha_gui[OSPKG_MAX_SHA256];
    char sha_gfx[OSPKG_MAX_SHA256], msha_gfx[OSPKG_MAX_SHA256];
    char sha_guilibs[OSPKG_MAX_SHA256], msha_guilibs[OSPKG_MAX_SHA256];
    char sha_legacy[OSPKG_MAX_SHA256], msha_legacy[OSPKG_MAX_SHA256];
    char sha_init[OSPKG_MAX_SHA256], msha_init[OSPKG_MAX_SHA256];
    char sha_badinit[OSPKG_MAX_SHA256], msha_badinit[OSPKG_MAX_SHA256];
    uint64_t sz_gui = 0, sz_gfx = 0, sz_guilibs = 0, sz_legacy = 0, sz_init = 0, sz_badinit = 0;

    build_v2_replaces_pkg(repo, "libgui", "0.1.0", 1, "-", NULL, 0,
                          "/lib/libgfx.so", "old-gfx-bytes",
                          "/lib/libgui-extra.so", "old-exclusive-bytes",
                          sha_gui, &sz_gui, msha_gui);
    build_v2_replaces_pkg(repo, "libgfx", "0.1.0", 2, "-", "libgui", 0,
                          "/lib/libgfx.so", "new-gfx-bytes",
                          NULL, NULL,
                          sha_gfx, &sz_gfx, msha_gfx);
    build_v2_replaces_pkg(repo, "gui-libs", "0.2.0", 3, "libgfx>=0.1.0", "libgui", 0,
                          "/lib/libwm.so", "new-wm-bytes",
                          NULL, NULL,
                          sha_guilibs, &sz_guilibs, msha_guilibs);
    build_v2_replaces_pkg(repo, "legacyapp", "0.1.0", 1, "libgui>=0.1.0", NULL, 0,
                          "/bin/legacyapp", "legacy-bin",
                          NULL, NULL,
                          sha_legacy, &sz_legacy, msha_legacy);
    build_v2_replaces_pkg(repo, "init", "0.1.0", 1, "-", NULL, 1,
                          "/sbin/init", "init-bin",
                          NULL, NULL,
                          sha_init, &sz_init, msha_init);
    build_v2_replaces_pkg(repo, "evil-init", "0.1.0", 1, "-", "init", 0,
                          "/sbin/evil-init", "evil",
                          NULL, NULL,
                          sha_badinit, &sz_badinit, msha_badinit);

    char rows[4096];
    snprintf(rows, sizeof(rows),
             "libgui\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "libgfx\t0.1.0\t2\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "gui-libs\t0.2.0\t3\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\tlibgfx>=0.1.0\t-\t%s\n"
             "legacyapp\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\tlibgui>=0.1.0\t-\t%s\n"
             "init\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n"
             "evil-init\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_gui, sha_gui, sha_gui, msha_gui,
             (unsigned long long)sz_gfx, sha_gfx, sha_gfx, msha_gfx,
             (unsigned long long)sz_guilibs, sha_guilibs, sha_guilibs, msha_guilibs,
             (unsigned long long)sz_legacy, sha_legacy, sha_legacy, msha_legacy,
             (unsigned long long)sz_init, sha_init, sha_init, msha_init,
             (unsigned long long)sz_badinit, sha_badinit, sha_badinit, msha_badinit);
    write_dev_index_v2(repo, "local-dev-rep1", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);

    const char *upd[] = { "--dev-repo", dev_url, "update" };
    assert(run_v2_args(root, upd, 3) == OSPKG_OK);

    /* Install libgui + legacyapp + init */
    const char *inst_old[] = { "--dev-repo", dev_url, "install", "legacyapp", "init" };
    assert(run_v2_args(root, inst_old, 5) == OSPKG_OK);

    /* 2. Reverse-dep guard: legacyapp still depends on libgui -> gui-libs install MUST fail */
    const char *inst_new[] = { "--dev-repo", dev_url, "install", "gui-libs" };
    assert(run_v2_args(root, inst_new, 4) == OSPKG_ERR_VERIFY);

    /* 3. Protected guard: replacing init MUST fail even with --force */
    const char *inst_evil[] = { "--dev-repo", dev_url, "--force", "install", "evil-init" };
    assert(run_v2_args(root, inst_evil, 5) == OSPKG_ERR_VERIFY);

    /* 4. Remove legacyapp, then install gui-libs (pulls libgfx):
     *    - /lib/libgfx.so handed off to libgfx with new bytes
     *    - /lib/libwm.so installed by gui-libs
     *    - /lib/libgui-extra.so deleted (exclusive to retired libgui)
     *    - libgui retired from installed.db */
    const char *rm_leg[] = { "--dev-repo", dev_url, "remove", "legacyapp" };
    assert(run_v2_args(root, rm_leg, 4) == OSPKG_OK);
    assert(run_v2_args(root, inst_new, 4) == OSPKG_OK);

    char p_gfx[OSPKG_MAX_PATH], p_wm[OSPKG_MAX_PATH], p_extra[OSPKG_MAX_PATH];
    snprintf(p_gfx, sizeof(p_gfx), "%s/lib/libgfx.so", root);
    snprintf(p_wm, sizeof(p_wm), "%s/lib/libwm.so", root);
    snprintf(p_extra, sizeof(p_extra), "%s/lib/libgui-extra.so", root);
    assert_file_eq(p_gfx, "new-gfx-bytes");
    assert_file_eq(p_wm, "new-wm-bytes");
    struct stat st;
    assert(stat(p_extra, &st) != 0);

    ospkg_ctx_t ctx;
    memset(&ctx, 0, sizeof(ctx));
    snprintf(ctx.root, sizeof(ctx.root), "%s", root);
    ospkg_db_t db;
    memset(&db, 0, sizeof(db));
    assert(ospkg_db_load(&ctx, &db) == 0);
    assert(ospkg_db_find_const(&db, "libgui") == NULL);
    assert(ospkg_db_find_const(&db, "libgfx") != NULL);
    assert(ospkg_db_find_const(&db, "gui-libs") != NULL);
    ospkg_db_free(&db);

    /* 5. Crash recovery via state/retire.pending: reinstall legacyapp (which pulls libgui? no, libgui has /lib/libgfx.so conflict),
     *    so test crash recovery cleanly with a fresh package pair (pkgold -> pkgnew). */
    char sha_old2[OSPKG_MAX_SHA256], msha_old2[OSPKG_MAX_SHA256];
    uint64_t sz_old2 = 0;
    build_v2_replaces_pkg(repo, "pkgold", "0.1.0", 1, "-", NULL, 0,
                          "/lib/pkgold.so", "pkgold-data",
                          NULL, NULL, sha_old2, &sz_old2, msha_old2);
    snprintf(rows, sizeof(rows),
             "pkgold\t0.1.0\t1\truntime\tx86_64\tany\tx86_64-sysv\tlib\t%llu\t%s\tobjects/sha256/%s\t-\t-\t%s\n",
             (unsigned long long)sz_old2, sha_old2, sha_old2, msha_old2);
    write_dev_index_v2(repo, "local-dev-rep2", "x86_64-clang",
                       "x86_64", "x86_64-uefi", "x86_64-sysv", rows);
    const char *inst_pkgold[] = { "--dev-repo", dev_url, "install", "pkgold" };
    assert(run_v2_args(root, inst_pkgold, 4) == OSPKG_OK);

    /* Simulate crash leaving state/retire.pending with pkgold */
    char rp[OSPKG_MAX_PATH];
    snprintf(rp, sizeof(rp), "%s/var/lib/pkg/state/retire.pending", root);
    write_str(rp, "pkgold\n");
    assert(ospkg_has_incomplete_txn(&ctx));
    const char *rec_args[] = { "recover" };
    assert(run_v2_args(root, rec_args, 1) == OSPKG_OK);
    assert(!ospkg_has_incomplete_txn(&ctx));
    assert(ospkg_db_load(&ctx, &db) == 0);
    assert(ospkg_db_find_const(&db, "pkgold") == NULL);
    ospkg_db_free(&db);

    ospkg_rm_rf(base);
}


static void test_fetch_retry_and_diagnostics(void)
{
    char base[OSPKG_MAX_PATH];
    snprintf(base, sizeof(base), "/tmp/ospkg-fetch-test-%ld", (long)getpid());
    ospkg_rm_rf(base);
    assert(ospkg_mkdir_p(base, 0755) == 0);

    char mock_curl[OSPKG_MAX_PATH];
    char state_file[OSPKG_MAX_PATH];
    char out_file[OSPKG_MAX_PATH];
    snprintf(mock_curl, sizeof(mock_curl), "%s/mock_curl.sh", base);
    snprintf(state_file, sizeof(state_file), "%s/state.txt", base);
    snprintf(out_file, sizeof(out_file), "%s/downloaded.bin", base);

    write_str(mock_curl,
              "#!/bin/sh\n"
              "STATE=\"$OSPKG_TEST_CURL_STATE\"\n"
              "COUNT=0\n"
              "if [ -f \"$STATE\" ]; then COUNT=$(cat \"$STATE\"); fi\n"
              "COUNT=$((COUNT + 1))\n"
              "echo \"$COUNT\" > \"$STATE\"\n"
              "URL=\"\"\n"
              "MAXTIME=\"\"\n"
              "PREV=\"\"\n"
              "for a in \"$@\"; do\n"
              "  if [ \"$PREV\" = \"--max-time\" ]; then MAXTIME=\"$a\"; fi\n"
              "  PREV=\"$a\"\n"
              "  URL=\"$a\"\n"
              "done\n"
              "case \"$URL\" in\n"
              "  *transient28*)\n"
              "    if [ \"$COUNT\" -eq 1 ]; then\n"
              "      echo 'curl: (28) Operation timed out after 30000 ms' >&2\n"
              "      exit 28\n"
              "    fi\n"
              "    printf 'payload-ok-t=%s' \"$MAXTIME\"\n"
              "    exit 0\n"
              "    ;;\n"
              "  *http404*)\n"
              "    echo 'curl: (22) The requested URL returned error: 404 Not Found' >&2\n"
              "    exit 22\n"
              "    ;;\n"
              "  *http503*)\n"
              "    if [ \"$COUNT\" -eq 1 ]; then\n"
              "      echo 'curl: (22) The requested URL returned error: 503 Service Unavailable' >&2\n"
              "      exit 22\n"
              "    fi\n"
              "    printf 'mem-ok-503'\n"
              "    exit 0\n"
              "    ;;\n"
              "  *oversize*)\n"
              "    printf '0123456789ABCDEF'\n"
              "    exit 0\n"
              "    ;;\n"
              "esac\n"
              "exit 1\n");
    assert(chmod(mock_curl, 0755) == 0);

    assert(setenv("OSPKG_TEST_CURL_BIN", mock_curl, 1) == 0);
    assert(setenv("OSPKG_TEST_CURL_STATE", state_file, 1) == 0);
    assert(setenv("OSPKG_TEST_NO_SLEEP", "1", 1) == 0);

    /* 1. Transient curl exit 28 retries and succeeds, honoring custom timeout=45 */
    unlink(state_file);
    ospkg_fetch_set_policy(45, 2);
    assert(ospkg_fetch_url("http://example.invalid/transient28", out_file, 1024) == OSPKG_OK);
    assert_file_eq(out_file, "payload-ok-t=45");
    assert_file_eq(state_file, "2\n");

    /* 2. HTTP 404 (exit 22) fails fast without retrying */
    unlink(state_file);
    char *mbuf = NULL;
    size_t mlen = 0;
    assert(ospkg_fetch_url_mem("http://example.invalid/http404", 1024, &mbuf, &mlen) == OSPKG_ERR_IO);
    assert(mbuf == NULL);
    assert_file_eq(state_file, "1\n");

    /* 3. HTTP 503 (exit 22) retries and succeeds */
    unlink(state_file);
    assert(ospkg_fetch_url_mem("http://example.invalid/http503", 1024, &mbuf, &mlen) == OSPKG_OK);
    assert(mbuf != NULL && mlen == 10 && strcmp(mbuf, "mem-ok-503") == 0);
    free(mbuf);
    mbuf = NULL;
    assert_file_eq(state_file, "2\n");

    /* 4. max_bytes overflow fails fast with OSPKG_ERR_VERIFY without retrying */
    unlink(state_file);
    assert(ospkg_fetch_url("http://example.invalid/oversize", out_file, 8) == OSPKG_ERR_VERIFY);
    assert_file_eq(state_file, "1\n");

    /* Restore default fetch policy and clean env */
    ospkg_fetch_set_policy(0, OSPKG_FETCH_DEFAULT_RETRIES);
    unsetenv("OSPKG_TEST_CURL_BIN");
    unsetenv("OSPKG_TEST_CURL_STATE");
    unsetenv("OSPKG_TEST_NO_SLEEP");
    ospkg_rm_rf(base);
}

HOST_CASE(ospkg, test_dry_run_two_tier_preview, NULL, test_dry_run_two_tier_preview, NULL)
HOST_CASE(ospkg, test_fetch_retry_and_diagnostics, NULL, test_fetch_retry_and_diagnostics, NULL)
HOST_CASE(ospkg, test_replaces_migration_and_recovery, NULL, test_replaces_migration_and_recovery, NULL)

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
