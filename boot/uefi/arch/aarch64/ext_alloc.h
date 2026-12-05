#ifndef OS01_AARCH64_UEFI_EXT_ALLOC_H
#define OS01_AARCH64_UEFI_EXT_ALLOC_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <core/bootinfo.h>

/* Two-tier TLV boot extension allocator for the AArch64 UEFI bootloader.
 *
 * Tier 1 (in-page): uses [ctx_phys + 256, ctx_phys + page_size) inside the
 *   already-allocated 4 KiB boot_context page. Invariant: ext_phys == 0 and
 *   ext_pages == 0 while in-page, so release() never frees ctx_phys and
 *   cache_handoff never double-flushes it.
 * Tier 2 (external): when appending would exceed capacity, allocates
 *   contiguous EfiLoaderData pages (capped at BOOT_EXT_MAX_SIZE / page_size
 *   = 16 pages), copies existing TLV bytes, frees any previous external
 *   allocation, and updates ctx->ext.phys / ext_phys / ext_pages.
 *
 * Pure freestanding header with callback ops so hosttests can exercise the
 * exact production state machine without UEFI BootServices.
 */

#define AARCH64_EXT_INLINE_OFFSET  UINT32_C(256)

struct aarch64_ext_alloc_ops {
    int  (*alloc_pages)(void *opaque, uint32_t pages,
                        uint64_t *phys_out, void **ptr_out);
    void (*free_pages)(void *opaque, uint64_t phys, uint32_t pages);
};

struct aarch64_ext_alloc_state {
    uint64_t ctx_phys;
    void    *ctx_ptr;
    uint32_t page_size;
    uint64_t ext_phys;   /* 0 while in-page; non-zero iff externally allocated */
    void    *ext_ptr;    /* active buffer pointer (in-page or external) */
    uint32_t ext_pages;  /* 0 while in-page; >0 iff externally allocated */
    uint32_t ext_cap;    /* current buffer capacity in bytes */
};

static inline void aarch64_ext_alloc_init(struct aarch64_ext_alloc_state *st,
                                          uint64_t ctx_phys,
                                          void *ctx_ptr,
                                          uint32_t page_size)
{
    if (!st)
        return;
    st->ctx_phys = ctx_phys;
    st->ctx_ptr = ctx_ptr;
    st->page_size = page_size;
    st->ext_phys = 0u;
    st->ext_pages = 0u;
    if (ctx_ptr && page_size > AARCH64_EXT_INLINE_OFFSET) {
        st->ext_ptr = (uint8_t *)ctx_ptr + AARCH64_EXT_INLINE_OFFSET;
        st->ext_cap = page_size - AARCH64_EXT_INLINE_OFFSET;
    } else {
        st->ext_ptr = (void *)0;
        st->ext_cap = 0u;
    }
}

static inline int aarch64_ext_alloc_append(struct aarch64_ext_alloc_state *st,
                                           struct boot_context *ctx,
                                           const struct aarch64_ext_alloc_ops *ops,
                                           void *opaque,
                                           uint32_t type,
                                           uint16_t rev,
                                           uint16_t flags,
                                           const void *payload,
                                           uint32_t payload_size)
{
    uint32_t cur_size;
    int rc;

    if (!st || !ctx || st->page_size == 0u ||
        (st->page_size & (st->page_size - 1u)) != 0u)
        return BOOT_EXT_ERR_INVALID;

    cur_size = (ctx->flags & BOOT_CONTEXT_HAS_EXT) ? ctx->ext.size : 0u;
    if (st->ext_ptr) {
        rc = boot_ext_append_raw(st->ext_ptr, st->ext_cap, &cur_size,
                                 type, rev, flags, payload, payload_size);
        if (rc == BOOT_EXT_OK) {
            ctx->ext.phys = (st->ext_pages != 0u)
                ? st->ext_phys
                : (st->ctx_phys + (uint64_t)AARCH64_EXT_INLINE_OFFSET);
            ctx->ext.size = cur_size;
            ctx->ext.reserved = 0u;
            ctx->flags |= BOOT_CONTEXT_HAS_EXT;
            return BOOT_EXT_OK;
        }
        if (rc != BOOT_EXT_ERR_NOSPC)
            return rc;
    }

    /* Need external page expansion. */
    if (!ops || !ops->alloc_pages)
        return BOOT_EXT_ERR_NOSPC;
    if (payload_size > BOOT_EXT_MAX_SIZE - (uint32_t)sizeof(struct boot_ext_header) - 7u)
        return BOOT_EXT_ERR_NOSPC;

    {
        uint32_t aligned_payload = (payload_size + 7u) & ~7u;
        uint32_t rec_size = (uint32_t)sizeof(struct boot_ext_header) + aligned_payload;
        uint32_t needed;
        uint32_t new_pages;
        uint32_t max_pages;
        uint32_t new_cap;
        uint64_t new_phys = 0u;
        void *new_ptr = (void *)0;
        uint8_t *dst;
        const uint8_t *src;
        uint32_t i;

        if (rec_size > BOOT_EXT_MAX_SIZE - cur_size)
            return BOOT_EXT_ERR_NOSPC;
        needed = cur_size + rec_size;
        new_pages = (needed + st->page_size - 1u) / st->page_size;
        max_pages = BOOT_EXT_MAX_SIZE / st->page_size;
        if (new_pages == 0u || new_pages > max_pages)
            return BOOT_EXT_ERR_NOSPC;
        new_cap = new_pages * st->page_size;

        if (ops->alloc_pages(opaque, new_pages, &new_phys, &new_ptr) != 0 ||
            new_phys == 0u || !new_ptr || (new_phys & UINT64_C(7)) != 0u)
            return BOOT_EXT_ERR_NOSPC;

        dst = (uint8_t *)new_ptr;
        src = (const uint8_t *)st->ext_ptr;
        for (i = 0u; i < cur_size; i++)
            dst[i] = src ? src[i] : 0u;
        for (i = cur_size; i < new_cap; i++)
            dst[i] = 0u;

        rc = boot_ext_append_raw(new_ptr, new_cap, &cur_size,
                                 type, rev, flags, payload, payload_size);
        if (rc != BOOT_EXT_OK) {
            if (ops->free_pages)
                ops->free_pages(opaque, new_phys, new_pages);
            return rc;
        }

        if (st->ext_phys != 0u && st->ext_pages != 0u && ops->free_pages)
            ops->free_pages(opaque, st->ext_phys, st->ext_pages);

        st->ext_phys = new_phys;
        st->ext_ptr = new_ptr;
        st->ext_pages = new_pages;
        st->ext_cap = new_cap;

        ctx->ext.phys = new_phys;
        ctx->ext.size = cur_size;
        ctx->ext.reserved = 0u;
        ctx->flags |= BOOT_CONTEXT_HAS_EXT;
        return BOOT_EXT_OK;
    }
}

static inline void aarch64_ext_alloc_release(struct aarch64_ext_alloc_state *st,
                                             const struct aarch64_ext_alloc_ops *ops,
                                             void *opaque)
{
    if (!st)
        return;
    if (st->ext_phys != 0u && st->ext_pages != 0u && ops && ops->free_pages)
        ops->free_pages(opaque, st->ext_phys, st->ext_pages);
    st->ext_phys = 0u;
    st->ext_pages = 0u;
    st->ext_ptr = (void *)0;
    st->ext_cap = 0u;
}

#endif /* OS01_AARCH64_UEFI_EXT_ALLOC_H */
