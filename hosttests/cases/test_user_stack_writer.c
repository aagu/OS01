/* @os01-test
 * id: test_user_stack_writer
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: user-stack-writer
 * scenarios: [memory.user_stack.writer]
 */
/*
 * Bounded user-stack writer (User VM 3 Task 1).
 *
 * The link group compiles the REAL shared TU kernel/memory/user_stack.c
 * with -DARCH_PAGE_OFFSET=0, so a fixture "physical" address is the host
 * address of a page image and the production Phy_To_Virt() collapses to
 * the identity map.  The three resident stack pages deliberately live in
 * non-adjacent slots of one poison-filled arena: a writer that assumed
 * "the next stack page is pa + 4096" would corrupt poison instead of the
 * second page.
 */
#include <test_framework.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <memory/user_stack.h>

#define PAGE_BYTES 4096u
#define ARENA_SLOTS 8u
#define POISON 0xA5u
#define SLOT_A 1u
#define SLOT_B 4u
#define SLOT_C 6u
#define LOG_CAP 8

/* Page-aligned: every fixture PA must be a real page base, exactly as the
 * architecture backends answer. */
static uint8_t g_arena[ARENA_SLOTS * PAGE_BYTES] __attribute__((aligned(PAGE_BYTES)));
static uint8_t g_snapshot[sizeof(g_arena)];

static const uint64_t g_base = 0x0000000040000000ULL;
static const uint64_t g_end = g_base + USER_PRODUCT_STACK_BYTES;

static uint64_t g_log_va[LOG_CAP];
static int g_log_count;
static int g_fail_at_call;   /* -1: never fail a lookup */
static uint64_t g_pa_skew;   /* nonzero: backend answers with a non-page base */

static void fixture_reset(void) {
    memset(g_arena, POISON, sizeof(g_arena));
    memcpy(g_snapshot, g_arena, sizeof(g_arena));
    memset(g_log_va, 0, sizeof(g_log_va));
    g_log_count = 0;
    g_fail_at_call = -1;
    g_pa_skew = 0;
}

static uint8_t *slot_page(uint64_t slot) {
    return g_arena + slot * PAGE_BYTES;
}

/* One lookup per page.  Only the first three stack pages are resident and
 * each answers with its own page image; every other VA is a miss. */
static int fixture_lookup(void *ctx, uint64_t page_va, uint64_t *pa_out) {
    (void)ctx;
    int call = g_log_count++;
    if (call < LOG_CAP)
        g_log_va[call] = page_va;
    if (g_fail_at_call >= 0 && call == g_fail_at_call)
        return -EFAULT;
    if (page_va < g_base || page_va >= g_end)
        return -EFAULT;
    if ((page_va & (PAGE_BYTES - 1u)) != 0)
        return -EFAULT;

    uint64_t index = (page_va - g_base) / PAGE_BYTES;
    uint64_t slot;
    switch (index) {
    case 0: slot = SLOT_A; break;
    case 1: slot = SLOT_B; break;
    case 2: slot = SLOT_C; break;
    default: return -EFAULT;   /* in range, but no resident leaf */
    }
    *pa_out = (uint64_t)(uintptr_t)slot_page(slot) + g_pa_skew;
    return 0;
}

/* Counts arena bytes that differ from the pre-write snapshot, ignoring the
 * two ranges the caller expects to have been written. */
static int unexpected_changes(const uint8_t *r1, size_t r1_len,
                              const uint8_t *r2, size_t r2_len) {
    int changed = 0;
    for (size_t i = 0; i < sizeof(g_arena); i++) {
        const uint8_t *p = g_arena + i;
        if (r1 && p >= r1 && p < r1 + r1_len)
            continue;
        if (r2 && p >= r2 && p < r2 + r2_len)
            continue;
        if (*p != g_snapshot[i])
            changed++;
    }
    return changed;
}

TEST_FUNC(test_stack_writer_discontiguous_pages) {
    /* The shared capacity every product stack VMA is committed at. */
    assert_eq(USER_PRODUCT_STACK_BYTES, 0x200000L);
    assert_eq(USER_PRODUCT_STACK_PAGES, 512);

    fixture_reset();

    uint8_t src[17];
    for (unsigned i = 0; i < sizeof(src); i++)
        src[i] = (uint8_t)(0x10u + i);

    /* 17 bytes starting 5 bytes before the end of the first stack page. */
    assert_eq(user_stack_write(g_base, g_end, g_base + 4091, src, sizeof(src),
                               fixture_lookup, NULL), 0);

    /* One lookup per touched page, in ascending order, nothing else. */
    assert_eq(g_log_count, 2);
    assert_eq(g_log_va[0], g_base);
    assert_eq(g_log_va[1], g_base + PAGE_BYTES);

    uint8_t *page_a = slot_page(SLOT_A);
    uint8_t *page_b = slot_page(SLOT_B);

    /* 5 bytes finish page A at its own offset; 12 bytes start page B. */
    assert_mem_eq(src, page_a + 4091, 5);
    assert_mem_eq(src + 5, page_b, 12);

    /* Everything else — page C, the rest of A and B, and the poison
     * between the page images — is byte-identical. */
    assert_eq(unexpected_changes(page_a + 4091, 5, page_b, 12), 0);

    /* A request ending exactly on a page boundary touches one page. */
    fixture_reset();
    assert_eq(user_stack_write(g_base, g_end, g_base + 4091, src, 5,
                               fixture_lookup, NULL), 0);
    assert_eq(g_log_count, 1);
    assert_eq(g_log_va[0], g_base);
    assert_mem_eq(src, slot_page(SLOT_A) + 4091, 5);
    assert_eq(unexpected_changes(slot_page(SLOT_A) + 4091, 5, NULL, 0), 0);

    /* A request starting exactly on a page boundary touches the next one. */
    fixture_reset();
    assert_eq(user_stack_write(g_base, g_end, g_base + PAGE_BYTES, src, 12,
                               fixture_lookup, NULL), 0);
    assert_eq(g_log_count, 1);
    assert_eq(g_log_va[0], g_base + PAGE_BYTES);
    assert_mem_eq(src, slot_page(SLOT_B), 12);
    assert_eq(unexpected_changes(slot_page(SLOT_B), 12, NULL, 0), 0);
}

TEST_FUNC(test_stack_writer_bounds_and_lookup_failure) {
    uint8_t src[32];
    memset(src, 0x5A, sizeof(src));

    /* Past the end address: rejected before the first lookup. */
    fixture_reset();
    assert_eq(user_stack_write(g_base, g_end, g_end - 1, src, 2,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 0);

    /* Below the base: rejected before the first lookup. */
    fixture_reset();
    assert_eq(user_stack_write(g_base, g_end, g_base - 1, src, 1,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 0);

    /* dst + len wraps around: only a subtraction check catches this. */
    fixture_reset();
    assert_eq(user_stack_write(0, UINT64_MAX, UINT64_MAX - 3, src, 8,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 0);

    /* A length that cannot fit what is left of the range. */
    fixture_reset();
    assert_eq(user_stack_write(g_base, g_end, g_base, src, SIZE_MAX,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 0);

    /* Empty writes at the end and at the base succeed without a lookup. */
    fixture_reset();
    assert_eq(user_stack_write(g_base, g_end, g_end, src, 0,
                               fixture_lookup, NULL), 0);
    assert_eq(user_stack_write(g_base, g_end, g_base, src, 0,
                               fixture_lookup, NULL), 0);
    assert_eq(g_log_count, 0);

    /* Empty writes outside the range are still range errors. */
    assert_eq(user_stack_write(g_base, g_end, g_end + 1, src, 0,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(user_stack_write(g_base, g_end, g_base - 1, src, 0,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 0);

    /* Second page lookup fails: -EFAULT, page one keeps its bytes, the
     * second page and every poison byte stay untouched. */
    fixture_reset();
    g_fail_at_call = 1;
    assert_eq(user_stack_write(g_base, g_end, g_base + 4091, src, 17,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 2);
    assert_eq(g_log_va[0], g_base);
    assert_eq(g_log_va[1], g_base + PAGE_BYTES);
    assert_mem_eq(src, slot_page(SLOT_A) + 4091, 5);
    assert_eq(unexpected_changes(slot_page(SLOT_A) + 4091, 5, NULL, 0), 0);

    /* First page lookup fails: nothing is written at all. */
    fixture_reset();
    g_fail_at_call = 0;
    assert_eq(user_stack_write(g_base, g_end, g_base, src, 17,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 1);
    assert_eq(unexpected_changes(NULL, 0, NULL, 0), 0);

    /* Backend answers with something that is not a page base. */
    fixture_reset();
    g_pa_skew = 1;
    assert_eq(user_stack_write(g_base, g_end, g_base, src, 17,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 1);
    assert_eq(unexpected_changes(NULL, 0, NULL, 0), 0);

    /* In-range VA with no resident leaf behind it. */
    fixture_reset();
    assert_eq(user_stack_write(g_base, g_end, g_base + 5 * PAGE_BYTES, src, 8,
                               fixture_lookup, NULL), -EFAULT);
    assert_eq(g_log_count, 1);
    assert_eq(unexpected_changes(NULL, 0, NULL, 0), 0);
}

TEST_LIST_BEGIN
    TEST_ENTRY(test_stack_writer_discontiguous_pages),
    TEST_ENTRY(test_stack_writer_bounds_and_lookup_failure),
TEST_LIST_END

int main(void) {
    RUN_ALL_TESTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
