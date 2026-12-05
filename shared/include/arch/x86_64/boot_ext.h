#ifndef _OS01_X86_64_BOOT_EXT_H
#define _OS01_X86_64_BOOT_EXT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <core/bootinfo.h>

/* x86_64-specific TLV boot extension policy helpers.
 *
 * Pure freestanding, zero <errno.h> / libc dependencies so host tests
 * and kernel code share identical validation logic.
 */

#define X86_64_EARLY_DIRECT_MAP_LIMIT  (UINT64_C(32) * UINT64_C(1024) * UINT64_C(1024))

static inline int x86_64_boot_ext_check_required_at(
    const struct boot_context *ctx,
    const void *ext_va,
    uint64_t direct_map_limit)
{
    const struct boot_ext_header *cur = (const struct boot_ext_header *)0;

    if (!ctx || !boot_context_valid(ctx))
        return BOOT_EXT_ERR_INVALID;
    if ((ctx->flags & BOOT_CONTEXT_HAS_EXT) == 0u)
        return BOOT_EXT_OK;

    if (ctx->ext.phys > direct_map_limit ||
        (uint64_t)ctx->ext.size > direct_map_limit - ctx->ext.phys)
        return BOOT_EXT_ERR_INVALID;

    if (!boot_ext_validate_stream(ext_va, ctx->ext.size))
        return BOOT_EXT_ERR_INVALID;

    while ((cur = boot_ext_next(ext_va, ctx->ext.size, cur)) !=
           (const struct boot_ext_header *)0) {
        if ((cur->flags & BOOT_EXT_FLAG_REQUIRED) != 0u)
            return BOOT_EXT_ERR_UNSUPPORTED;
    }
    return BOOT_EXT_OK;
}

#endif /* _OS01_X86_64_BOOT_EXT_H */
