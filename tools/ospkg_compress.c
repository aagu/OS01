/*
 * tools/ospkg_compress.c — Host compression helper for OS01 ospkg packages.
 *
 * Uses OS01's pinned thirdpart/zstd and thirdpart/lz4 sources so mk_pkg_repo.py
 * and host/QEMU tests can build deterministic .tar.zst and .tar.lz4 packages
 * without depending on external host CLI tools or Python bindings.
 *
 * Usage:
 *   ospkg-compress <zstd|lz4> [-d] [-l <level>] [input_file output_file]
 *   If input_file/output_file are omitted (or "-"), reads stdin and writes stdout.
 */

#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zstd.h"
#include "lz4frame.h"

#include "ospkg_codec.h"

#define IO_CHUNK_SIZE 65536u

static int write_all(FILE *fp, const void *buf, size_t len)
{
    if (len == 0) {
        return 0;
    }
    return fwrite(buf, 1, len, fp) == len ? 0 : -1;
}

static int compress_zstd(FILE *fin, FILE *fout, int level)
{
    ZSTD_CCtx *cctx = ZSTD_createCCtx();
    if (!cctx) {
        fprintf(stderr, "ospkg-compress: ZSTD_createCCtx failed\n");
        return 1;
    }

    size_t r = ZSTD_CCtx_setParameter(cctx, ZSTD_c_compressionLevel, level);
    if (ZSTD_isError(r)) {
        fprintf(stderr, "ospkg-compress: invalid zstd level %d: %s\n",
                level, ZSTD_getErrorName(r));
        ZSTD_freeCCtx(cctx);
        return 1;
    }
    r = ZSTD_CCtx_setParameter(cctx, ZSTD_c_checksumFlag, 1);
    if (ZSTD_isError(r)) {
        fprintf(stderr, "ospkg-compress: zstd checksumFlag failed: %s\n",
                ZSTD_getErrorName(r));
        ZSTD_freeCCtx(cctx);
        return 1;
    }

    size_t in_cap = ZSTD_CStreamInSize();
    size_t out_cap = ZSTD_CStreamOutSize();
    uint8_t *in_buf = (uint8_t *)malloc(in_cap);
    uint8_t *out_buf = (uint8_t *)malloc(out_cap);
    if (!in_buf || !out_buf) {
        fprintf(stderr, "ospkg-compress: out of memory\n");
        free(in_buf);
        free(out_buf);
        ZSTD_freeCCtx(cctx);
        return 1;
    }

    int rc = 0;
    for (;;) {
        size_t nread = fread(in_buf, 1, in_cap, fin);
        if (ferror(fin)) {
            fprintf(stderr, "ospkg-compress: read error: %s\n", strerror(errno));
            rc = 1;
            break;
        }
        int last = feof(fin);
        ZSTD_EndDirective mode = last ? ZSTD_e_end : ZSTD_e_continue;
        ZSTD_inBuffer input = { in_buf, nread, 0 };

        for (;;) {
            ZSTD_outBuffer output = { out_buf, out_cap, 0 };
            size_t rem = ZSTD_compressStream2(cctx, &output, &input, mode);
            if (ZSTD_isError(rem)) {
                fprintf(stderr, "ospkg-compress: zstd compress error: %s\n",
                        ZSTD_getErrorName(rem));
                rc = 1;
                break;
            }
            if (write_all(fout, out_buf, output.pos) != 0) {
                fprintf(stderr, "ospkg-compress: write error: %s\n", strerror(errno));
                rc = 1;
                break;
            }
            if (last ? (rem == 0) : (input.pos == input.size)) {
                break;
            }
        }
        if (rc != 0 || last) {
            break;
        }
    }

    free(in_buf);
    free(out_buf);
    ZSTD_freeCCtx(cctx);
    return rc;
}

static const char *codec_name(ospkg_codec_t codec)
{
    return codec == OSPKG_CODEC_ZSTD ? "zstd" : "lz4";
}

static int host_read_cb(void *ctx, uint8_t *buf, size_t cap, size_t *got)
{
    FILE *fin = (FILE *)ctx;
    size_t n = fread(buf, 1, cap, fin);
    if (ferror(fin)) {
        return -1;
    }
    *got = n;
    return 0;
}

static void report_decompress_error(const ospkg_codec_stream_t *dec,
                                    ospkg_codec_t codec)
{
    switch (dec->error) {
    case OSPKG_CODEC_ERR_IO:
        fprintf(stderr, "ospkg-compress: read error: %s\n", strerror(errno));
        break;
    case OSPKG_CODEC_ERR_TRUNCATED:
        fprintf(stderr, "ospkg-compress: truncated %s frame\n", codec_name(codec));
        break;
    case OSPKG_CODEC_ERR_TRAILING:
        fprintf(stderr, "ospkg-compress: trailing data after %s frame\n",
                codec_name(codec));
        break;
    default:
        fprintf(stderr, "ospkg-compress: %s decompress error\n", codec_name(codec));
        break;
    }
}

static int decompress_stream(FILE *fin, FILE *fout, ospkg_codec_t codec)
{
    ospkg_codec_stream_t dec;
    if (ospkg_codec_stream_init(&dec, codec, host_read_cb, fin, 0) != 0) {
        fprintf(stderr, "ospkg-compress: %s decompress init failed\n",
                codec_name(codec));
        return 1;
    }

    uint8_t out_buf[IO_CHUNK_SIZE];
    int rc = 0;
    for (;;) {
        ssize_t n = ospkg_codec_stream_read(&dec, out_buf, sizeof(out_buf));
        if (n < 0) {
            report_decompress_error(&dec, codec);
            rc = 1;
            break;
        }
        if (n == 0) {
            break;
        }
        if (write_all(fout, out_buf, (size_t)n) != 0) {
            fprintf(stderr, "ospkg-compress: write error: %s\n", strerror(errno));
            rc = 1;
            break;
        }
    }
    if (rc == 0 && ospkg_codec_stream_finish(&dec) != 0) {
        report_decompress_error(&dec, codec);
        rc = 1;
    }
    ospkg_codec_stream_close(&dec);
    return rc;
}

static int compress_lz4(FILE *fin, FILE *fout, int level)
{
    LZ4F_cctx *cctx = NULL;
    LZ4F_errorCode_t err = LZ4F_createCompressionContext(&cctx, LZ4F_VERSION);
    if (LZ4F_isError(err)) {
        fprintf(stderr, "ospkg-compress: LZ4F_createCompressionContext failed: %s\n",
                LZ4F_getErrorName(err));
        return 1;
    }

    LZ4F_preferences_t prefs;
    memset(&prefs, 0, sizeof(prefs));
    prefs.frameInfo.blockSizeID = LZ4F_max64KB;
    prefs.frameInfo.blockMode = LZ4F_blockLinked;
    prefs.frameInfo.contentChecksumFlag = LZ4F_contentChecksumEnabled;
    prefs.compressionLevel = level;

    size_t out_cap = LZ4F_compressBound(IO_CHUNK_SIZE, &prefs);
    if (out_cap < LZ4F_HEADER_SIZE_MAX) {
        out_cap = LZ4F_HEADER_SIZE_MAX;
    }
    uint8_t *in_buf = (uint8_t *)malloc(IO_CHUNK_SIZE);
    uint8_t *out_buf = (uint8_t *)malloc(out_cap);
    if (!in_buf || !out_buf) {
        fprintf(stderr, "ospkg-compress: out of memory\n");
        free(in_buf);
        free(out_buf);
        LZ4F_freeCompressionContext(cctx);
        return 1;
    }

    int rc = 0;
    size_t hdr_sz = LZ4F_compressBegin(cctx, out_buf, out_cap, &prefs);
    if (LZ4F_isError(hdr_sz)) {
        fprintf(stderr, "ospkg-compress: LZ4F_compressBegin failed: %s\n",
                LZ4F_getErrorName(hdr_sz));
        rc = 1;
    } else if (write_all(fout, out_buf, hdr_sz) != 0) {
        fprintf(stderr, "ospkg-compress: write error: %s\n", strerror(errno));
        rc = 1;
    }

    while (rc == 0) {
        size_t nread = fread(in_buf, 1, IO_CHUNK_SIZE, fin);
        if (ferror(fin)) {
            fprintf(stderr, "ospkg-compress: read error: %s\n", strerror(errno));
            rc = 1;
            break;
        }
        if (nread == 0) {
            break;
        }
        size_t csz = LZ4F_compressUpdate(cctx, out_buf, out_cap, in_buf, nread, NULL);
        if (LZ4F_isError(csz)) {
            fprintf(stderr, "ospkg-compress: LZ4F_compressUpdate failed: %s\n",
                    LZ4F_getErrorName(csz));
            rc = 1;
            break;
        }
        if (write_all(fout, out_buf, csz) != 0) {
            fprintf(stderr, "ospkg-compress: write error: %s\n", strerror(errno));
            rc = 1;
            break;
        }
    }

    if (rc == 0) {
        size_t end_sz = LZ4F_compressEnd(cctx, out_buf, out_cap, NULL);
        if (LZ4F_isError(end_sz)) {
            fprintf(stderr, "ospkg-compress: LZ4F_compressEnd failed: %s\n",
                    LZ4F_getErrorName(end_sz));
            rc = 1;
        } else if (write_all(fout, out_buf, end_sz) != 0) {
            fprintf(stderr, "ospkg-compress: write error: %s\n", strerror(errno));
            rc = 1;
        }
    }

    free(in_buf);
    free(out_buf);
    LZ4F_freeCompressionContext(cctx);
    return rc;
}

static void usage(void)
{
    fprintf(stderr,
            "Usage: ospkg-compress <zstd|lz4> [-d] [-l <level>] [input output]\n");
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        usage();
        return 2;
    }

    const char *codec = argv[1];
    int is_zstd = (strcmp(codec, "zstd") == 0);
    int is_lz4 = (strcmp(codec, "lz4") == 0);
    if (!is_zstd && !is_lz4) {
        usage();
        return 2;
    }

    int decompress = 0;
    int level = is_zstd ? 3 : 0;
    const char *in_path = NULL;
    const char *out_path = NULL;

    for (int i = 2; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0) {
            decompress = 1;
        } else if (strcmp(argv[i], "-l") == 0 && i + 1 < argc) {
            level = atoi(argv[++i]);
        } else if (!in_path) {
            in_path = argv[i];
        } else if (!out_path) {
            out_path = argv[i];
        } else {
            usage();
            return 2;
        }
    }

    FILE *fin = stdin;
    FILE *fout = stdout;
    if (in_path && strcmp(in_path, "-") != 0) {
        fin = fopen(in_path, "rb");
        if (!fin) {
            fprintf(stderr, "ospkg-compress: open '%s': %s\n", in_path, strerror(errno));
            return 1;
        }
    }
    if (out_path && strcmp(out_path, "-") != 0) {
        fout = fopen(out_path, "wb");
        if (!fout) {
            fprintf(stderr, "ospkg-compress: open '%s': %s\n", out_path, strerror(errno));
            if (fin != stdin) fclose(fin);
            return 1;
        }
    }

    int rc;
    if (is_zstd) {
        rc = decompress ? decompress_stream(fin, fout, OSPKG_CODEC_ZSTD)
                        : compress_zstd(fin, fout, level);
    } else {
        rc = decompress ? decompress_stream(fin, fout, OSPKG_CODEC_LZ4)
                        : compress_lz4(fin, fout, level);
    }

    if (fflush(fout) != 0) {
        fprintf(stderr, "ospkg-compress: flush error: %s\n", strerror(errno));
        rc = 1;
    }
    if (fin != stdin) fclose(fin);
    if (fout != stdout) fclose(fout);
    return rc;
}
