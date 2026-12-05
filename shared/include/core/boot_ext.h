#ifndef _OS01_CORE_BOOT_EXT_H
#define _OS01_CORE_BOOT_EXT_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* Freestanding, arch-neutral TLV boot extension stream ABI.
 *
 * Shared by both UEFI bootloaders (LLP64/COFF on x86_64, LP64 on aarch64),
 * pre-MMU early boot code (.boot.text.early_mmu), kernel consumers, and
 * host tests. All fields use fixed-width integer types and zero libc/errno
 * dependencies.
 */

struct boot_ext_region {
    uint64_t phys;      /* 8B-aligned physical address; 0 iff HAS_EXT clear */
    uint32_t size;      /* total valid TLV stream bytes (8B-aligned, >= 16); 0 iff HAS_EXT clear */
    uint32_t reserved;  /* must be 0 */
};

struct boot_ext_header {
    uint32_t type;      /* [31:16] namespace, [15:0] record ID (0 invalid) */
    uint32_t size;      /* total record bytes incl. 16B header + payload + padding, 8B-aligned, >= 16 */
    uint16_t rev;       /* per-record revision */
    uint16_t flags;     /* bit 0: BOOT_EXT_FLAG_REQUIRED; other bits must be 0 */
    uint32_t reserved;  /* must be 0 */
};

#define BOOT_EXT_TYPE(ns, id)   ((((uint32_t)(ns)) << 16) | ((uint32_t)(id) & UINT32_C(0xffff)))
#define BOOT_EXT_NS_COMMON      UINT32_C(0x0000)
#define BOOT_EXT_NS_X86_64      UINT32_C(0x0001)
#define BOOT_EXT_NS_AARCH64     UINT32_C(0x0002)

#define BOOT_EXT_FLAG_REQUIRED  ((uint16_t)(1u << 0))
#define BOOT_EXT_MAX_RECORDS    UINT32_C(64)
#define BOOT_EXT_MAX_SIZE       UINT32_C(65536) /* 64 KiB (16 x 4 KiB pages) */

enum boot_ext_status {
    BOOT_EXT_OK              =  0,
    BOOT_EXT_ERR_INVALID     = -1,
    BOOT_EXT_ERR_NOSPC       = -2,
    BOOT_EXT_ERR_LIMIT       = -3,
    BOOT_EXT_ERR_UNSUPPORTED = -4,
};

_Static_assert(sizeof(struct boot_ext_region) == 16u, "boot_ext_region size");
_Static_assert(offsetof(struct boot_ext_region, phys) == 0u, "boot_ext_region.phys");
_Static_assert(offsetof(struct boot_ext_region, size) == 8u, "boot_ext_region.size");
_Static_assert(offsetof(struct boot_ext_region, reserved) == 12u, "boot_ext_region.reserved");

_Static_assert(sizeof(struct boot_ext_header) == 16u, "boot_ext_header size");
_Static_assert(offsetof(struct boot_ext_header, type) == 0u, "boot_ext_header.type");
_Static_assert(offsetof(struct boot_ext_header, size) == 4u, "boot_ext_header.size");
_Static_assert(offsetof(struct boot_ext_header, rev) == 8u, "boot_ext_header.rev");
_Static_assert(offsetof(struct boot_ext_header, flags) == 10u, "boot_ext_header.flags");
_Static_assert(offsetof(struct boot_ext_header, reserved) == 12u, "boot_ext_header.reserved");

/* Always-inline freestanding validator safe to call from pre-MMU
 * .boot.text.early_mmu without pulling in any libc or high-VA symbol. */
static inline __attribute__((always_inline)) bool boot_ext_validate_stream(
    const void *base, uint32_t size)
{
    const uint8_t *p = (const uint8_t *)base;
    uint32_t off = 0u;
    uint32_t count = 0u;

    if (!p || size < (uint32_t)sizeof(struct boot_ext_header) ||
        size > BOOT_EXT_MAX_SIZE || (size & 7u) != 0u)
        return false;
    if (((uint64_t)p & UINT64_C(7)) != 0u)
        return false;

    while (off < size) {
        uint32_t rem = size - off;
        const struct boot_ext_header *hdr;

        if (rem < (uint32_t)sizeof(struct boot_ext_header))
            return false;
        if (count >= BOOT_EXT_MAX_RECORDS)
            return false;

        hdr = (const struct boot_ext_header *)(const void *)(p + off);
        if (hdr->type == 0u || hdr->reserved != 0u ||
            (hdr->flags & (uint16_t)~BOOT_EXT_FLAG_REQUIRED) != 0u)
            return false;
        if (hdr->size < (uint32_t)sizeof(struct boot_ext_header) ||
            (hdr->size & 7u) != 0u || hdr->size > rem)
            return false;

        off += hdr->size;
        count++;
    }
    return off == size && count > 0u;
}

static inline const struct boot_ext_header *boot_ext_next(
    const void *base, uint32_t size, const struct boot_ext_header *cur)
{
    const uint8_t *p = (const uint8_t *)base;
    uint32_t off;
    const struct boot_ext_header *hdr;

    if (!p || size < (uint32_t)sizeof(struct boot_ext_header) ||
        size > BOOT_EXT_MAX_SIZE || (size & 7u) != 0u ||
        ((uint64_t)p & UINT64_C(7)) != 0u)
        return (const struct boot_ext_header *)0;

    if (!cur) {
        off = 0u;
    } else {
        const uint8_t *cp = (const uint8_t *)cur;
        uint64_t base_addr = (uint64_t)p;
        uint64_t cur_addr = (uint64_t)cp;
        uint32_t cur_off;

        if (cur_addr < base_addr || cur_addr - base_addr >= (uint64_t)size)
            return (const struct boot_ext_header *)0;
        cur_off = (uint32_t)(cur_addr - base_addr);
        if ((cur_off & 7u) != 0u ||
            size - cur_off < (uint32_t)sizeof(struct boot_ext_header))
            return (const struct boot_ext_header *)0;
        if (cur->size < (uint32_t)sizeof(struct boot_ext_header) ||
            (cur->size & 7u) != 0u || cur->size > size - cur_off)
            return (const struct boot_ext_header *)0;
        off = cur_off + cur->size;
        if (off == size)
            return (const struct boot_ext_header *)0;
    }

    if (size - off < (uint32_t)sizeof(struct boot_ext_header))
        return (const struct boot_ext_header *)0;
    hdr = (const struct boot_ext_header *)(const void *)(p + off);
    if (hdr->type == 0u || hdr->reserved != 0u ||
        (hdr->flags & (uint16_t)~BOOT_EXT_FLAG_REQUIRED) != 0u ||
        hdr->size < (uint32_t)sizeof(struct boot_ext_header) ||
        (hdr->size & 7u) != 0u || hdr->size > size - off)
        return (const struct boot_ext_header *)0;
    return hdr;
}

static inline const struct boot_ext_header *boot_ext_find(
    const void *base, uint32_t size, uint32_t type, uint32_t index)
{
    const struct boot_ext_header *cur = (const struct boot_ext_header *)0;
    uint32_t seen = 0u;

    if (type == 0u || !boot_ext_validate_stream(base, size))
        return (const struct boot_ext_header *)0;

    while ((cur = boot_ext_next(base, size, cur)) != (const struct boot_ext_header *)0) {
        if (cur->type == type) {
            if (seen == index)
                return cur;
            seen++;
        }
    }
    return (const struct boot_ext_header *)0;
}

static inline uint32_t boot_ext_count(
    const void *base, uint32_t size, uint32_t type)
{
    const struct boot_ext_header *cur = (const struct boot_ext_header *)0;
    uint32_t count = 0u;

    if (type == 0u || !boot_ext_validate_stream(base, size))
        return 0u;

    while ((cur = boot_ext_next(base, size, cur)) != (const struct boot_ext_header *)0) {
        if (cur->type == type)
            count++;
    }
    return count;
}

static inline int boot_ext_append_raw(
    void *base, uint32_t capacity, uint32_t *size_inout,
    uint32_t type, uint16_t rev, uint16_t flags,
    const void *payload, uint32_t payload_size)
{
    uint8_t *dst = (uint8_t *)base;
    const uint8_t *src = (const uint8_t *)payload;
    uint32_t cur_size;
    uint32_t aligned_payload;
    uint32_t rec_size;
    uint32_t existing_count = 0u;
    uint32_t off = 0u;
    struct boot_ext_header *hdr;
    uint32_t i;

    if (!dst || !size_inout || type == 0u ||
        (flags & (uint16_t)~BOOT_EXT_FLAG_REQUIRED) != 0u)
        return BOOT_EXT_ERR_INVALID;
    if (payload_size > 0u && !src)
        return BOOT_EXT_ERR_INVALID;
    if (((uint64_t)dst & UINT64_C(7)) != 0u)
        return BOOT_EXT_ERR_INVALID;

    cur_size = *size_inout;
    if (capacity > BOOT_EXT_MAX_SIZE || (capacity & 7u) != 0u ||
        cur_size > capacity || (cur_size & 7u) != 0u)
        return BOOT_EXT_ERR_INVALID;

    while (off < cur_size) {
        uint32_t rem = cur_size - off;
        const struct boot_ext_header *eh;
        if (rem < (uint32_t)sizeof(struct boot_ext_header))
            return BOOT_EXT_ERR_INVALID;
        eh = (const struct boot_ext_header *)(const void *)(dst + off);
        if (eh->type == 0u || eh->reserved != 0u ||
            (eh->flags & (uint16_t)~BOOT_EXT_FLAG_REQUIRED) != 0u ||
            eh->size < (uint32_t)sizeof(struct boot_ext_header) ||
            (eh->size & 7u) != 0u || eh->size > rem)
            return BOOT_EXT_ERR_INVALID;
        off += eh->size;
        existing_count++;
        if (existing_count >= BOOT_EXT_MAX_RECORDS)
            return BOOT_EXT_ERR_LIMIT;
    }

    if (payload_size > BOOT_EXT_MAX_SIZE - (uint32_t)sizeof(struct boot_ext_header) - 7u)
        return BOOT_EXT_ERR_NOSPC;
    aligned_payload = (payload_size + 7u) & ~7u;
    rec_size = (uint32_t)sizeof(struct boot_ext_header) + aligned_payload;
    if (rec_size > BOOT_EXT_MAX_SIZE - cur_size || rec_size > capacity - cur_size)
        return BOOT_EXT_ERR_NOSPC;

    hdr = (struct boot_ext_header *)(void *)(dst + cur_size);
    hdr->type = type;
    hdr->size = rec_size;
    hdr->rev = rev;
    hdr->flags = flags;
    hdr->reserved = 0u;

    for (i = 0u; i < payload_size; i++)
        dst[cur_size + (uint32_t)sizeof(struct boot_ext_header) + i] = src[i];
    for (i = payload_size; i < aligned_payload; i++)
        dst[cur_size + (uint32_t)sizeof(struct boot_ext_header) + i] = 0u;

    *size_inout = cur_size + rec_size;
    return BOOT_EXT_OK;
}

#endif /* _OS01_CORE_BOOT_EXT_H */
