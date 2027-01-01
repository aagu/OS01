/* @os01-test
 * id: test_page_log
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: page-log
 * scenarios: [memory.page_log.host]
 */

#include "test_framework.h"
#include <memory/page_log.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Mock PMM 4K allocator for testing the default alloc_ops == NULL path. */
static int g_pmm_allocs = 0;
static int g_pmm_frees = 0;
static int g_pmm_fail_after = -1;

uint64_t alloc_4k_page(void)
{
    if (g_pmm_fail_after >= 0 && g_pmm_allocs >= g_pmm_fail_after)
        return 0;
    void *p = NULL;
    if (posix_memalign(&p, 4096, 4096) != 0)
        return 0;
    memset(p, 0, 4096);
    g_pmm_allocs++;
    return (uint64_t)(uintptr_t)p;
}

void free_4k_page(uint64_t pa)
{
    if (!pa)
        return;
    g_pmm_frees++;
    free((void *)(uintptr_t)pa);
}

/* Custom block allocator for deterministic multi-block & OOM testing. */
struct custom_alloc_ctx {
    size_t block_bytes;
    int allocs;
    int frees;
    int fail_after; /* -1 = unlimited */
};

static void *custom_alloc_block(void *ctx, size_t *out_block_bytes)
{
    struct custom_alloc_ctx *c = (struct custom_alloc_ctx *)ctx;
    if (c->fail_after >= 0 && c->allocs >= c->fail_after)
        return NULL;
    void *p = calloc(1, c->block_bytes);
    if (!p)
        return NULL;
    c->allocs++;
    *out_block_bytes = c->block_bytes;
    return p;
}

static void custom_free_block(void *ctx, void *blk)
{
    struct custom_alloc_ctx *c = (struct custom_alloc_ctx *)ctx;
    if (!blk)
        return;
    c->frees++;
    free(blk);
}

static const struct page_log_alloc_ops k_custom_ops = {
    .alloc_block = custom_alloc_block,
    .free_block = custom_free_block,
};

struct sample_entry {
    uint64_t seq;
    uint64_t va;
    uint64_t pa;
    uint64_t old_pte;
    uint64_t new_pte;
    uint64_t flags;
};

_Static_assert(sizeof(struct sample_entry) == 48, "sample_entry must be 48 bytes");

static void test_empty_log_and_free(void)
{
    struct custom_alloc_ctx actx = { .block_bytes = 256, .fail_after = -1 };
    struct page_log log;
    page_log_init(&log, sizeof(uint64_t), &k_custom_ops, &actx);

    int fwd = 0;
    PAGE_LOG_FOR_EACH(&log, uint64_t, e) {
        (void)e;
        fwd++;
    }
    int rev = 0;
    PAGE_LOG_FOR_EACH_REV(&log, uint64_t, e) {
        (void)e;
        rev++;
    }

    assert_eq(fwd, 0);
    assert_eq(rev, 0);
    assert_eq(log.total_count, 0ULL);
    assert_eq(actx.allocs, 0);

    page_log_free(&log);
    assert_eq(actx.frees, 0);
}

static void test_multi_block_forward_and_reverse_order(void)
{
    /* Block size = 24B header + 4 * 8B = 56B -> exactly 4 entries per block. */
    struct custom_alloc_ctx actx = {
        .block_bytes = sizeof(struct page_log_block) + 4 * sizeof(uint64_t),
        .fail_after = -1,
    };
    struct page_log log;
    page_log_init(&log, sizeof(uint64_t), &k_custom_ops, &actx);

    const uint64_t N = 15; /* spans 4 blocks: 4 + 4 + 4 + 3 */
    for (uint64_t i = 0; i < N; i++) {
        uint64_t *slot = (uint64_t *)page_log_push(&log);
        assert_true(slot != NULL);
        *slot = 1000ULL + i;
    }

    assert_eq(log.total_count, N);
    assert_eq(log.cap_per_block, 4U);
    assert_eq(actx.allocs, 4);

    uint64_t idx = 0;
    PAGE_LOG_FOR_EACH(&log, uint64_t, e) {
        assert_eq(*e, 1000ULL + idx);
        idx++;
    }
    assert_eq(idx, N);

    uint64_t rev_idx = N;
    PAGE_LOG_FOR_EACH_REV(&log, uint64_t, e) {
        assert_true(rev_idx > 0);
        rev_idx--;
        assert_eq(*e, 1000ULL + rev_idx);
    }
    assert_eq(rev_idx, 0ULL);

    page_log_free(&log);
    assert_eq(actx.frees, 4);
    assert_eq(log.total_count, 0ULL);
    assert_true(log.head == NULL && log.tail == NULL);
}

static void test_default_4k_pmm_allocator_packing(void)
{
    g_pmm_allocs = 0;
    g_pmm_frees = 0;
    g_pmm_fail_after = -1;

    struct page_log log;
    page_log_init(&log, sizeof(struct sample_entry), NULL, NULL);

    /* (4096 - 24) / 48 = 84 entries per 4 KiB page. Push 200 -> 3 pages. */
    const uint64_t N = 200;
    for (uint64_t i = 0; i < N; i++) {
        struct sample_entry *e = (struct sample_entry *)page_log_push(&log);
        assert_true(e != NULL);
        e->seq = i;
        e->va = 0x10000ULL + i * 0x1000ULL;
        e->pa = 0x80000000ULL + i * 0x1000ULL;
        e->old_pte = i * 3ULL;
        e->new_pte = i * 5ULL;
        e->flags = i & 7ULL;
    }

    assert_eq(log.cap_per_block, 84U);
    assert_eq(g_pmm_allocs, 3);
    assert_eq(log.total_count, N);

    uint64_t expected = N;
    PAGE_LOG_FOR_EACH_REV(&log, struct sample_entry, e) {
        expected--;
        assert_eq(e->seq, expected);
        assert_eq(e->va, 0x10000ULL + expected * 0x1000ULL);
    }
    assert_eq(expected, 0ULL);

    page_log_free(&log);
    assert_eq(g_pmm_frees, 3);
}

static void test_oom_preserves_prior_entries_for_rollback(void)
{
    struct custom_alloc_ctx actx = {
        .block_bytes = sizeof(struct page_log_block) + 3 * sizeof(uint64_t),
        .fail_after = 2, /* allow 2 blocks = 6 entries; 7th push fails */
    };
    struct page_log log;
    page_log_init(&log, sizeof(uint64_t), &k_custom_ops, &actx);

    for (uint64_t i = 0; i < 6; i++) {
        uint64_t *slot = (uint64_t *)page_log_push(&log);
        assert_true(slot != NULL);
        *slot = i + 1;
    }
    assert_true(page_log_push(&log) == NULL);
    assert_eq(log.total_count, 6ULL);
    assert_eq(actx.allocs, 2);

    uint64_t expected = 6;
    PAGE_LOG_FOR_EACH_REV(&log, uint64_t, e) {
        assert_eq(*e, expected);
        expected--;
    }
    assert_eq(expected, 0ULL);

    page_log_free(&log);
    assert_eq(actx.frees, 2);
}

HOST_CASE(page_log, test_empty_log_and_free, NULL, test_empty_log_and_free, NULL);
HOST_CASE(page_log, test_multi_block_forward_and_reverse_order, NULL, test_multi_block_forward_and_reverse_order, NULL);
HOST_CASE(page_log, test_default_4k_pmm_allocator_packing, NULL, test_default_4k_pmm_allocator_packing, NULL);
HOST_CASE(page_log, test_oom_preserves_prior_entries_for_rollback, NULL, test_oom_preserves_prior_entries_for_rollback, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
