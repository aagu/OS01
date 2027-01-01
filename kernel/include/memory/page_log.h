/* kernel/include/memory/page_log.h — arch-neutral chunked page-backed log.
 *
 * Replaces per-entry kmalloc linked lists in fork() and copy-on-write
 * staging paths with contiguous fixed-size blocks (default: 4 KiB pages
 * from PMM, or caller-supplied block allocator).
 */

#ifndef _MEMORY_PAGE_LOG_H
#define _MEMORY_PAGE_LOG_H

#include <stddef.h>
#include <stdint.h>

struct page_log_block {
    struct page_log_block *next;
    struct page_log_block *prev;
    uint32_t count;
    uint32_t capacity;
    /* Entries start immediately after this 24-byte (8-byte aligned) header. */
};

struct page_log_alloc_ops {
    void *(*alloc_block)(void *ctx, size_t *out_block_bytes);
    void  (*free_block)(void *ctx, void *blk);
};

struct page_log {
    struct page_log_block *head;
    struct page_log_block *tail;
    const struct page_log_alloc_ops *alloc_ops; /* NULL => alloc_4k_page / free_4k_page */
    void    *alloc_ctx;
    uint32_t entry_size;
    uint32_t cap_per_block;
    uint64_t total_count;
};

void  page_log_init(struct page_log *log, uint32_t entry_size,
                    const struct page_log_alloc_ops *alloc_ops, void *alloc_ctx);
void *page_log_push(struct page_log *log);
void  page_log_free(struct page_log *log);

static inline uint8_t *page_log_block_data(struct page_log_block *blk)
{
    return (uint8_t *)(blk + 1);
}

/* Forward and reverse iteration helpers.
 * Note: `continue` advances to the next entry; to exit early, use `goto`
 * or `return` rather than `break`. */
#define PAGE_LOG_FOR_EACH(log_ptr, elem_type, elem_var) \
    for (struct page_log_block *_pl_blk = (log_ptr)->head; \
         _pl_blk != NULL; \
         _pl_blk = _pl_blk->next) \
        for (uint32_t _pl_idx = 0; _pl_idx < _pl_blk->count; _pl_idx++) \
            for (elem_type *elem_var = (elem_type *)(void *)(page_log_block_data(_pl_blk) + \
                     (size_t)_pl_idx * (size_t)(log_ptr)->entry_size); \
                 elem_var != NULL; \
                 elem_var = NULL)

#define PAGE_LOG_FOR_EACH_REV(log_ptr, elem_type, elem_var) \
    for (struct page_log_block *_pl_blk = (log_ptr)->tail; \
         _pl_blk != NULL; \
         _pl_blk = _pl_blk->prev) \
        for (uint32_t _pl_idx = _pl_blk->count; _pl_idx-- > 0; ) \
            for (elem_type *elem_var = (elem_type *)(void *)(page_log_block_data(_pl_blk) + \
                     (size_t)_pl_idx * (size_t)(log_ptr)->entry_size); \
                 elem_var != NULL; \
                 elem_var = NULL)

#endif /* _MEMORY_PAGE_LOG_H */
