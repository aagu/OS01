/* ospkg_codec.c — Shared streaming zstd/lz4 decoder for ospkg. */
#include "ospkg_codec.h"

#include <stdlib.h>
#include <string.h>

#include "zstd.h"
#include "lz4frame.h"

#define OSPKG_CODEC_IN_CAP  16384u
#define OSPKG_CODEC_OUT_CAP 16384u

ospkg_codec_t ospkg_codec_detect(const uint8_t *magic, size_t len)
{
    if (magic) {
        if (len >= 4 &&
            magic[0] == OSPKG_CODEC_ZSTD_MAGIC_0 &&
            magic[1] == OSPKG_CODEC_ZSTD_MAGIC_1 &&
            magic[2] == OSPKG_CODEC_ZSTD_MAGIC_2 &&
            magic[3] == OSPKG_CODEC_ZSTD_MAGIC_3) {
            return OSPKG_CODEC_ZSTD;
        }
        if (len >= 4 &&
            magic[0] == OSPKG_CODEC_LZ4_MAGIC_0 &&
            magic[1] == OSPKG_CODEC_LZ4_MAGIC_1 &&
            magic[2] == OSPKG_CODEC_LZ4_MAGIC_2 &&
            magic[3] == OSPKG_CODEC_LZ4_MAGIC_3) {
            return OSPKG_CODEC_LZ4;
        }
        if (len >= 2 &&
            magic[0] == OSPKG_CODEC_GZIP_MAGIC_0 &&
            magic[1] == OSPKG_CODEC_GZIP_MAGIC_1) {
            return OSPKG_CODEC_GZIP;
        }
    }
    return OSPKG_CODEC_NONE;
}

void ospkg_codec_stream_close(ospkg_codec_stream_t *st)
{
    if (!st) {
        return;
    }
    if (st->zctx) {
        ZSTD_freeDCtx((ZSTD_DCtx *)st->zctx);
    }
    if (st->lctx) {
        LZ4F_freeDecompressionContext((LZ4F_dctx *)st->lctx);
    }
    free(st->in_buf);
    free(st->out_buf);
    memset(st, 0, sizeof(*st));
}

int ospkg_codec_stream_init(ospkg_codec_stream_t *st, ospkg_codec_t codec,
                            ospkg_codec_read_fn read, void *read_ctx,
                            uint64_t max_out)
{
    if (!st || !read || (codec != OSPKG_CODEC_ZSTD && codec != OSPKG_CODEC_LZ4)) {
        return -1;
    }
    memset(st, 0, sizeof(*st));
    st->codec = codec;
    st->read = read;
    st->read_ctx = read_ctx;
    st->max_out = max_out;
    st->in_cap = OSPKG_CODEC_IN_CAP;
    st->out_cap = OSPKG_CODEC_OUT_CAP;
    st->in_buf = (uint8_t *)malloc(st->in_cap);
    st->out_buf = (uint8_t *)malloc(st->out_cap);
    if (!st->in_buf || !st->out_buf) {
        st->error = OSPKG_CODEC_ERR_IO;
        ospkg_codec_stream_close(st);
        return -1;
    }

    if (codec == OSPKG_CODEC_ZSTD) {
        st->zctx = ZSTD_createDCtx();
        if (!st->zctx) {
            st->error = OSPKG_CODEC_ERR_IO;
            ospkg_codec_stream_close(st);
            return -1;
        }
    } else {
        LZ4F_dctx *lctx = NULL;
        LZ4F_errorCode_t err = LZ4F_createDecompressionContext(&lctx, LZ4F_VERSION);
        if (LZ4F_isError(err)) {
            st->error = OSPKG_CODEC_ERR_IO;
            ospkg_codec_stream_close(st);
            return -1;
        }
        st->lctx = lctx;
    }
    return 0;
}

static int codec_fill_input(ospkg_codec_stream_t *st)
{
    if (st->in_pos < st->in_size || st->in_eof) {
        return 0;
    }
    size_t got = 0;
    if (st->read(st->read_ctx, st->in_buf, st->in_cap, &got) != 0) {
        st->error = OSPKG_CODEC_ERR_IO;
        return -1;
    }
    if (got == 0) {
        st->in_eof = true;
        st->in_pos = 0;
        st->in_size = 0;
        return 0;
    }
    st->in_pos = 0;
    st->in_size = got;
    return 0;
}

static int codec_check_no_trailing_input(ospkg_codec_stream_t *st)
{
    if (st->in_pos < st->in_size) {
        st->error = OSPKG_CODEC_ERR_TRAILING;
        return -1;
    }
    if (!st->in_eof) {
        uint8_t extra = 0;
        size_t got = 0;
        if (st->read(st->read_ctx, &extra, 1, &got) != 0) {
            st->error = OSPKG_CODEC_ERR_IO;
            return -1;
        }
        if (got == 0) {
            st->in_eof = true;
            return 0;
        }
        st->error = OSPKG_CODEC_ERR_TRAILING;
        return -1;
    }
    return 0;
}

ssize_t ospkg_codec_stream_read(ospkg_codec_stream_t *st, void *dst, size_t len)
{
    if (!st || !dst) {
        return -1;
    }
    if (len == 0) {
        return 0;
    }
    if (st->error != OSPKG_CODEC_ERR_NONE) {
        return -1;
    }

    for (;;) {
        if (st->out_pos < st->out_size) {
            size_t avail = st->out_size - st->out_pos;
            size_t take = (avail < len) ? avail : len;
            if (st->max_out != 0 &&
                (st->total_out > st->max_out ||
                 (uint64_t)take > st->max_out - st->total_out)) {
                st->error = OSPKG_CODEC_ERR_LIMIT;
                return -1;
            }
            memcpy(dst, st->out_buf + st->out_pos, take);
            st->out_pos += take;
            st->total_out += (uint64_t)take;
            return (ssize_t)take;
        }

        if (st->stream_eof) {
            return 0;
        }

        if (st->frame_done) {
            if (codec_check_no_trailing_input(st) != 0) {
                return -1;
            }
            st->stream_eof = true;
            return 0;
        }

        if (codec_fill_input(st) != 0) {
            return -1;
        }
        if (st->in_pos == st->in_size && st->in_eof) {
            st->error = OSPKG_CODEC_ERR_TRUNCATED;
            return -1;
        }

        st->out_pos = 0;
        st->out_size = 0;

        if (st->codec == OSPKG_CODEC_ZSTD) {
            ZSTD_inBuffer input = { st->in_buf, st->in_size, st->in_pos };
            ZSTD_outBuffer output = { st->out_buf, st->out_cap, 0 };
            size_t ret = ZSTD_decompressStream((ZSTD_DCtx *)st->zctx,
                                               &output, &input);
            if (ZSTD_isError(ret)) {
                st->error = OSPKG_CODEC_ERR_CORRUPT;
                return -1;
            }
            st->in_pos = input.pos;
            st->out_size = output.pos;
            if (ret == 0) {
                st->frame_done = true;
            } else if (output.pos == 0 && st->in_pos == st->in_size &&
                       st->in_eof) {
                st->error = OSPKG_CODEC_ERR_TRUNCATED;
                return -1;
            }
        } else {
            size_t src_sz = st->in_size - st->in_pos;
            size_t dst_sz = st->out_cap;
            size_t ret = LZ4F_decompress((LZ4F_dctx *)st->lctx, st->out_buf,
                                         &dst_sz, st->in_buf + st->in_pos,
                                         &src_sz, NULL);
            if (LZ4F_isError(ret)) {
                st->error = OSPKG_CODEC_ERR_CORRUPT;
                return -1;
            }
            st->in_pos += src_sz;
            st->out_size = dst_sz;
            if (ret == 0) {
                st->frame_done = true;
            } else if (src_sz == 0 && dst_sz == 0) {
                st->error = OSPKG_CODEC_ERR_CORRUPT;
                return -1;
            }
        }
    }
}

int ospkg_codec_stream_finish(ospkg_codec_stream_t *st)
{
    if (!st || st->error != OSPKG_CODEC_ERR_NONE) {
        return -1;
    }
    if (!st->frame_done || !st->stream_eof) {
        if (!st->frame_done) {
            st->error = OSPKG_CODEC_ERR_TRUNCATED;
        } else {
            st->error = OSPKG_CODEC_ERR_TRAILING;
        }
        return -1;
    }
    if (codec_check_no_trailing_input(st) != 0) {
        return -1;
    }
    return 0;
}
