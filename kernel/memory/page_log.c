/* kernel/memory/page_log.c — arch-neutral chunked page-backed log. */

#include <memory/memory.h>
#include <memory/page_log.h>
#include <memory/pmm.h>

static void *page_log_default_alloc(size_t *out_block_bytes)
{
    uint64_t pa = alloc_4k_page();
    if (!pa)
        return NULL;
    *out_block_bytes = PAGE_4K_SIZE;
    return (void *)Phy_To_Virt(pa);
}

static void page_log_default_free(void *blk)
{
    if (!blk)
        return;
    free_4k_page(Virt_To_Phy(blk));
}

void page_log_init(struct page_log *log, uint32_t entry_size,
                   const struct page_log_alloc_ops *alloc_ops, void *alloc_ctx)
{
    if (!log)
        return;
    log->head = NULL;
    log->tail = NULL;
    log->alloc_ops = alloc_ops;
    log->alloc_ctx = alloc_ctx;
    log->entry_size = entry_size;
    log->cap_per_block = 0;
    log->total_count = 0;
}

void *page_log_push(struct page_log *log)
{
    if (!log || log->entry_size == 0)
        return NULL;

    struct page_log_block *blk = log->tail;
    if (!blk || blk->count >= blk->capacity) {
        size_t block_bytes = 0;
        void *raw = NULL;

        if (log->alloc_ops) {
            if (!log->alloc_ops->alloc_block)
                return NULL;
            raw = log->alloc_ops->alloc_block(log->alloc_ctx, &block_bytes);
        } else {
            raw = page_log_default_alloc(&block_bytes);
        }
        if (!raw)
            return NULL;

        if (block_bytes <= sizeof(struct page_log_block)) {
            if (log->alloc_ops) {
                if (log->alloc_ops->free_block)
                    log->alloc_ops->free_block(log->alloc_ctx, raw);
            } else {
                page_log_default_free(raw);
            }
            return NULL;
        }

        uint32_t cap = (uint32_t)((block_bytes - sizeof(struct page_log_block)) /
                                  (size_t)log->entry_size);
        if (cap == 0) {
            if (log->alloc_ops) {
                if (log->alloc_ops->free_block)
                    log->alloc_ops->free_block(log->alloc_ctx, raw);
            } else {
                page_log_default_free(raw);
            }
            return NULL;
        }

        blk = (struct page_log_block *)raw;
        blk->next = NULL;
        blk->prev = log->tail;
        blk->count = 0;
        blk->capacity = cap;
        if (log->tail)
            log->tail->next = blk;
        else
            log->head = blk;
        log->tail = blk;
        if (log->cap_per_block == 0)
            log->cap_per_block = cap;
    }

    void *slot = (void *)(page_log_block_data(blk) +
                          (size_t)blk->count * (size_t)log->entry_size);
    blk->count++;
    log->total_count++;
    return slot;
}

void page_log_free(struct page_log *log)
{
    if (!log)
        return;

    struct page_log_block *blk = log->head;
    while (blk) {
        struct page_log_block *next = blk->next;
        if (log->alloc_ops) {
            if (log->alloc_ops->free_block)
                log->alloc_ops->free_block(log->alloc_ctx, blk);
        } else {
            page_log_default_free(blk);
        }
        blk = next;
    }

    log->head = NULL;
    log->tail = NULL;
    log->cap_per_block = 0;
    log->total_count = 0;
}
