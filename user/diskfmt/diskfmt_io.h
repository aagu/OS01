#ifndef OS01_DISKFMT_IO_H
#define OS01_DISKFMT_IO_H

#include <stddef.h>
#include <stdint.h>

typedef struct diskfmt_io {
    void    *ctx;
    uint64_t total_bytes;
    uint32_t sector_size;
    int (*read_at)(void *ctx, uint64_t byte_offset, void *buf, size_t len);
    int (*write_at)(void *ctx, uint64_t byte_offset, const void *buf, size_t len);
    int (*sync)(void *ctx);
    int (*get_random)(void *ctx, void *buf, size_t len);
} diskfmt_io_t;

static inline void diskfmt_put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
}

static inline void diskfmt_put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static inline void diskfmt_put_le64(uint8_t *p, uint64_t v)
{
    diskfmt_put_le32(p, (uint32_t)(v & 0xFFFFFFFFULL));
    diskfmt_put_le32(p + 4, (uint32_t)((v >> 32) & 0xFFFFFFFFULL));
}

#endif /* OS01_DISKFMT_IO_H */
