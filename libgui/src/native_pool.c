/*
 * native_pool.c — 每平台 16 字节对齐边界标记双向合并内存池
 *
 * 不变量：
 *   - 池内存由匿名 mmap 分配，pool_total 为 16 字节对齐总字节数；
 *   - 每个块布局：[header 16B][payload 16B 对齐][footer 16B]；
 *   - 已分配块的完整块字节计入 pool->used，空闲块的完整块字节计入
 *     pool->free_bytes，故 pool->used + pool->free_bytes == pool->total
 *     恒成立；全部释放后 pool->used == 0；
 *   - alloc(0) 返回 NULL 且不修改池状态。
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#include <gui_pool_private.h>

#define POOL_ALIGN          16u
#define POOL_HDR_SIZE       16u
#define POOL_FTR_SIZE       16u
#define POOL_OVERHEAD       (POOL_HDR_SIZE + POOL_FTR_SIZE)
#define POOL_MIN_SPLIT_BLK  (POOL_OVERHEAD + POOL_ALIGN)

#define POOL_MAGIC_ALLOC    0x47504131u /* "GPA1" */
#define POOL_MAGIC_FREE     0x47504630u /* "GPF0" */

typedef struct {
    uint64_t size;  /* 完整块字节数（含 header + payload + footer） */
    uint32_t magic;
    uint32_t pad;
} pool_tag_t;

_Static_assert(sizeof(pool_tag_t) == POOL_HDR_SIZE, "pool_tag_t must be 16 bytes");

struct gui_pool {
    uint8_t *base;
    size_t   total;
    uint64_t used;
    uint64_t free_bytes;
    uint64_t max_used;
};

static size_t align_up(size_t n, size_t align)
{
    return (n + align - 1u) & ~(align - 1u);
}

static pool_tag_t *block_footer(uint8_t *blk, uint64_t blk_size)
{
    return (pool_tag_t *)(void *)(blk + blk_size - POOL_FTR_SIZE);
}

static void write_block_tags(uint8_t *blk, uint64_t blk_size, uint32_t magic)
{
    pool_tag_t *hdr = (pool_tag_t *)(void *)blk;
    pool_tag_t *ftr = block_footer(blk, blk_size);
    hdr->size = blk_size;
    hdr->magic = magic;
    hdr->pad = 0;
    ftr->size = blk_size;
    ftr->magic = magic;
    ftr->pad = 0;
}

gui_pool_t *gui_pool_create(size_t total_bytes)
{
    if (total_bytes == 0)
        total_bytes = GUI_NATIVE_POOL_BYTES;
    if (total_bytes < POOL_MIN_SPLIT_BLK) {
        errno = EINVAL;
        return NULL;
    }
    total_bytes = align_up(total_bytes, 4096u);

    gui_pool_t *pool = (gui_pool_t *)calloc(1, sizeof(*pool));
    if (!pool) {
        errno = ENOMEM;
        return NULL;
    }

    void *mem = mmap(NULL, total_bytes, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (mem == MAP_FAILED || mem == NULL) {
        free(pool);
        errno = ENOMEM;
        return NULL;
    }

    pool->base = (uint8_t *)mem;
    pool->total = total_bytes;
    pool->used = 0;
    pool->free_bytes = (uint64_t)total_bytes;
    pool->max_used = 0;

    write_block_tags(pool->base, (uint64_t)total_bytes, POOL_MAGIC_FREE);
    return pool;
}

void gui_pool_destroy(gui_pool_t *pool)
{
    if (!pool)
        return;
    if (pool->base && pool->total > 0)
        munmap(pool->base, pool->total);
    free(pool);
}

void *gui_pool_alloc(gui_pool_t *pool, size_t size)
{
    if (!pool || size == 0)
        return NULL;
    if (size > pool->total - POOL_OVERHEAD)
        return NULL;

    size_t aligned_payload = align_up(size, POOL_ALIGN);
    if (aligned_payload < size || aligned_payload > pool->total - POOL_OVERHEAD)
        return NULL;
    uint64_t need = (uint64_t)aligned_payload + POOL_OVERHEAD;

    uint8_t *cur = pool->base;
    uint8_t *end = pool->base + pool->total;

    while (cur < end) {
        pool_tag_t *hdr = (pool_tag_t *)(void *)cur;
        uint64_t blk_size = hdr->size;
        if (blk_size < POOL_MIN_SPLIT_BLK || cur + blk_size > end)
            return NULL;

        if (hdr->magic == POOL_MAGIC_FREE && blk_size >= need) {
            uint64_t rem = blk_size - need;
            uint64_t alloc_size;
            if (rem >= POOL_MIN_SPLIT_BLK) {
                alloc_size = need;
                write_block_tags(cur, alloc_size, POOL_MAGIC_ALLOC);
                write_block_tags(cur + alloc_size, rem, POOL_MAGIC_FREE);
            } else {
                alloc_size = blk_size;
                write_block_tags(cur, alloc_size, POOL_MAGIC_ALLOC);
            }
            pool->used += alloc_size;
            pool->free_bytes -= alloc_size;
            if (pool->used > pool->max_used)
                pool->max_used = pool->used;
            return cur + POOL_HDR_SIZE;
        }
        cur += blk_size;
    }

    return NULL;
}

void gui_pool_free(gui_pool_t *pool, void *ptr)
{
    if (!pool || !ptr)
        return;

    uint8_t *p = (uint8_t *)ptr;
    uint8_t *end = pool->base + pool->total;
    if (p < pool->base + POOL_HDR_SIZE || p >= end)
        return;

    uint8_t *blk = p - POOL_HDR_SIZE;
    pool_tag_t *hdr = (pool_tag_t *)(void *)blk;
    if (hdr->magic != POOL_MAGIC_ALLOC)
        return;

    uint64_t blk_size = hdr->size;
    if (blk_size < POOL_MIN_SPLIT_BLK || blk + blk_size > end)
        return;

    pool->used -= blk_size;
    pool->free_bytes += blk_size;

    /* 尝试与后一个空闲块合并 */
    uint8_t *next_blk = blk + blk_size;
    if (next_blk < end) {
        pool_tag_t *nhdr = (pool_tag_t *)(void *)next_blk;
        if (nhdr->magic == POOL_MAGIC_FREE &&
            nhdr->size >= POOL_MIN_SPLIT_BLK &&
            next_blk + nhdr->size <= end) {
            blk_size += nhdr->size;
        }
    }

    /* 尝试与前一个空闲块合并 */
    if (blk > pool->base) {
        pool_tag_t *pftr = (pool_tag_t *)(void *)(blk - POOL_FTR_SIZE);
        if (pftr->magic == POOL_MAGIC_FREE &&
            pftr->size >= POOL_MIN_SPLIT_BLK &&
            pftr->size <= (uint64_t)(blk - pool->base)) {
            uint8_t *prev_blk = blk - pftr->size;
            pool_tag_t *phdr = (pool_tag_t *)(void *)prev_blk;
            if (phdr->magic == POOL_MAGIC_FREE && phdr->size == pftr->size) {
                blk = prev_blk;
                blk_size += phdr->size;
            }
        }
    }

    write_block_tags(blk, blk_size, POOL_MAGIC_FREE);
}

void gui_pool_get_stats(const gui_pool_t *pool, gui_pool_stats_t *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof(*out));
    if (!pool)
        return;
    out->total = (uint64_t)pool->total;
    out->used = pool->used;
    out->free_bytes = pool->free_bytes;
    out->max_used = pool->max_used;
}
