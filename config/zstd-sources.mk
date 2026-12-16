# config/zstd-sources.mk — Explicit source list for thirdpart/zstd (v1.5.7).
# Paths are relative to thirdpart/zstd/lib/.

ZSTD_COMMON_SOURCES := \
	common/debug.c \
	common/entropy_common.c \
	common/error_private.c \
	common/fse_decompress.c \
	common/pool.c \
	common/threading.c \
	common/xxhash.c \
	common/zstd_common.c

ZSTD_COMPRESS_SOURCES := \
	compress/fse_compress.c \
	compress/hist.c \
	compress/huf_compress.c \
	compress/zstd_compress.c \
	compress/zstd_compress_literals.c \
	compress/zstd_compress_sequences.c \
	compress/zstd_compress_superblock.c \
	compress/zstd_double_fast.c \
	compress/zstd_fast.c \
	compress/zstd_lazy.c \
	compress/zstd_ldm.c \
	compress/zstd_opt.c \
	compress/zstd_preSplit.c

ZSTD_DECOMPRESS_SOURCES := \
	decompress/huf_decompress.c \
	decompress/zstd_ddict.c \
	decompress/zstd_decompress.c \
	decompress/zstd_decompress_block.c

ZSTD_PUBLIC_HEADERS := \
	zstd.h \
	zstd_errors.h
