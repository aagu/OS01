/* ospkg_codec.h — Shared compression magic and streaming decoder for ospkg.
 *
 * Compiled into both the host ospkg-compress helper (tools/ospkg_compress.c)
 * and the target ospkg package manager (user/ospkg/ospkg_pkg.c) so archive
 * format detection, frame termination, trailing-byte and truncation handling
 * live in a single place.
 */
#ifndef OSPKG_CODEC_H
#define OSPKG_CODEC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

/* Shared compression magic bytes (first bytes of the archive stream). */
#define OSPKG_CODEC_ZSTD_MAGIC_0 0x28u
#define OSPKG_CODEC_ZSTD_MAGIC_1 0xB5u
#define OSPKG_CODEC_ZSTD_MAGIC_2 0x2Fu
#define OSPKG_CODEC_ZSTD_MAGIC_3 0xFDu

#define OSPKG_CODEC_LZ4_MAGIC_0 0x04u
#define OSPKG_CODEC_LZ4_MAGIC_1 0x22u
#define OSPKG_CODEC_LZ4_MAGIC_2 0x4Du
#define OSPKG_CODEC_LZ4_MAGIC_3 0x18u

#define OSPKG_CODEC_GZIP_MAGIC_0 0x1Fu
#define OSPKG_CODEC_GZIP_MAGIC_1 0x8Bu

/* Bytes needed to identify zstd/lz4; gzip only needs the first two. */
#define OSPKG_CODEC_MAGIC_LEN 4u

typedef enum {
    OSPKG_CODEC_NONE = 0,
    OSPKG_CODEC_ZSTD,
    OSPKG_CODEC_LZ4,
    OSPKG_CODEC_GZIP,
} ospkg_codec_t;

/* Shared decoder error classification. */
typedef enum {
    OSPKG_CODEC_ERR_NONE = 0,
    OSPKG_CODEC_ERR_IO,
    OSPKG_CODEC_ERR_CORRUPT,
    OSPKG_CODEC_ERR_TRUNCATED,
    OSPKG_CODEC_ERR_TRAILING,
    OSPKG_CODEC_ERR_LIMIT,
} ospkg_codec_error_t;

/* Identify a codec from the leading bytes of an archive stream. */
ospkg_codec_t ospkg_codec_detect(const uint8_t *magic, size_t len);

/* Read up to cap compressed bytes into buf.
 * Returns 0 on success (*got == 0 signals clean EOF) or -1 on I/O error. */
typedef int (*ospkg_codec_read_fn)(void *ctx, uint8_t *buf, size_t cap,
                                   size_t *got);

typedef struct {
    ospkg_codec_t codec;
    void *zctx;
    void *lctx;
    uint8_t *in_buf;
    size_t in_cap;
    size_t in_size;
    size_t in_pos;
    uint8_t *out_buf;
    size_t out_cap;
    size_t out_size;
    size_t out_pos;
    bool in_eof;
    bool frame_done;
    bool stream_eof;
    uint64_t total_out;
    uint64_t max_out; /* 0 = unlimited */
    ospkg_codec_error_t error;
    ospkg_codec_read_fn read;
    void *read_ctx;
} ospkg_codec_stream_t;

/* Initialize an in-process zstd/lz4 streaming decoder.
 * max_out == 0 means unlimited decompressed output. Returns 0 or -1. */
int ospkg_codec_stream_init(ospkg_codec_stream_t *st, ospkg_codec_t codec,
                            ospkg_codec_read_fn read, void *read_ctx,
                            uint64_t max_out);

/* Read up to len decompressed bytes.
 * Returns >0 bytes read, 0 on clean EOF, -1 on error (see st->error). */
ssize_t ospkg_codec_stream_read(ospkg_codec_stream_t *st, void *dst,
                                size_t len);

/* Require the frame to have ended with no trailing bytes or truncation.
 * Returns 0 on success or -1 on error (see st->error). */
int ospkg_codec_stream_finish(ospkg_codec_stream_t *st);

/* Release decoder contexts and buffers. */
void ospkg_codec_stream_close(ospkg_codec_stream_t *st);

#endif
