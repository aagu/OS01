/*
 * Embedded LZ4 wrapper for wm_proto v2 pixel tiles.
 *
 * Isolates all upstream LZ4 symbols as static/hidden so libwm.a and libwm.so
 * export zero LZ4_* symbols and carry zero external runtime dependencies
 * beyond libc's memcpy/memmove/memset.
 */
#include <wm/wm_proto.h>

#include <limits.h>
#include <stddef.h>
#include <stdint.h>

#define LZ4_STATIC_LINKING_ONLY_DISABLE_MEMORY_ALLOCATION 1
#define LZ4LIB_VISIBILITY static

/* Upstream lz4.c omits LZ4LIB_API on 6 internal helpers; rename them to private symbols. */
#define LZ4_compress_destSize_extState           wm_lz4_priv_compress_destSize_extState
#define LZ4_compress_fast_extState_fastReset     wm_lz4_priv_compress_fast_extState_fastReset
#define LZ4_compress_forceExtDict                wm_lz4_priv_compress_forceExtDict
#define LZ4_decompress_safe_forceExtDict         wm_lz4_priv_decompress_safe_forceExtDict
#define LZ4_decompress_safe_partial_forceExtDict wm_lz4_priv_decompress_safe_partial_forceExtDict
#define LZ4_loadDict_internal                    wm_lz4_priv_loadDict_internal

#include "../../thirdpart/lz4/lib/lz4.c"

__attribute__((visibility("default")))
int wm_proto_lz4_compress(const uint8_t *src, size_t src_len,
                          uint8_t *dst, size_t dst_cap) {
    int rc;

    if (!src || !dst || src_len == 0u || dst_cap == 0u) {
        return -1;
    }
    if (src_len > (size_t)INT_MAX || dst_cap > (size_t)INT_MAX) {
        return -1;
    }

    rc = LZ4_compress_default((const char *)src, (char *)dst,
                              (int)src_len, (int)dst_cap);
    if (rc <= 0) {
        return -1;
    }
    return rc;
}

__attribute__((visibility("default")))
int wm_proto_lz4_decompress(const uint8_t *src, size_t src_len,
                            uint8_t *dst, size_t dst_cap) {
    int rc;

    if (!src || !dst || src_len == 0u || dst_cap == 0u) {
        return -1;
    }
    if (src_len > (size_t)INT_MAX || dst_cap > (size_t)INT_MAX) {
        return -1;
    }

    rc = LZ4_decompress_safe((const char *)src, (char *)dst,
                             (int)src_len, (int)dst_cap);
    if (rc <= 0) {
        return -1;
    }
    return rc;
}
