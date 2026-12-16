# config/lz4-sources.mk — Explicit source list for thirdpart/lz4 (v1.10.0).
# Paths are relative to thirdpart/lz4/lib/.

LZ4_SOURCES := \
	lz4.c \
	lz4hc.c \
	lz4frame.c \
	xxhash.c

LZ4_PUBLIC_HEADERS := \
	lz4.h \
	lz4hc.h \
	lz4frame.h \
	lz4frame_static.h
