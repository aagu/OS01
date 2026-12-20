/* @os01-test
 * id: test_user_memory_helpers_suite
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: user-memory-helpers-suite
 * scenarios: [memory.user_stack.writer, memory.user_resident.ownership]
 */
/* Aggregated user-memory helpers host suite
 * (consolidates test_user_stack_writer and test_user_resident). */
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

/* ── Aggregated from test_user_resident.c ── */
#include <memory/user_resident.h>
#include <memory/pmm.h>

/* ── Event-recording PMM / 2M-release stubs ─────────────────────── */
static int g_free_4k_calls;
static uint64_t g_last_free_4k_pa;

static int g_free_2m_calls;
static uint64_t g_last_free_2m_pa;

static int g_cow_release_calls;
static uint64_t g_last_cow_pa;
static int g_cow_release_rc;
static bool g_cow_release_last;

static void reset_events(void) {
    g_free_4k_calls = 0;
    g_last_free_4k_pa = 0;
    g_free_2m_calls = 0;
    g_last_free_2m_pa = 0;
    g_cow_release_calls = 0;
    g_last_cow_pa = 0;
    g_cow_release_rc = 0;
    g_cow_release_last = false;
}

void free_4k_page(uint64_t phys) {
    g_free_4k_calls++;
    g_last_free_4k_pa = phys;
}

int pmm_cow_release(uint64_t phys, bool *last) {
    g_cow_release_calls++;
    g_last_cow_pa = phys;
    if (g_cow_release_rc < 0)
        return g_cow_release_rc;
    if (last)
        *last = g_cow_release_last;
    return 0;
}

static void record_free_2m(uint64_t pa) {
    g_free_2m_calls++;
    g_last_free_2m_pa = pa;
}

static void assert_leaf_cleared(const struct user_resident_leaf *leaf) {
    struct user_resident_leaf zero = {0};
    assert_true(memcmp(leaf, &zero, sizeof(zero)) == 0);
}

TEST_FUNC(test_release_by_owner) {
    const uint64_t pa = 0x800000ULL;

    /* 1. Exclusive 4 KiB (present): one free_4k_page, clears snapshot, repeat is no-op. */
    reset_events();
    struct user_resident_leaf leaf = {
        .va = 0x400000ULL,
        .pa = pa,
        .span = 0x1000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_EXCLUSIVE,
    };
    assert_eq(user_resident_release(&leaf, record_free_2m), 0);
    assert_eq(g_free_4k_calls, 1);
    assert_eq(g_last_free_4k_pa, pa);
    assert_eq(g_free_2m_calls, 0);
    assert_eq(g_cow_release_calls, 0);
    assert_leaf_cleared(&leaf);

    reset_events();
    assert_eq(user_resident_release(&leaf, record_free_2m), 0);
    assert_eq(g_free_4k_calls, 0);
    assert_eq(g_free_2m_calls, 0);
    assert_eq(g_cow_release_calls, 0);

    /* 2. Exclusive 4 KiB (stashed): same single free_4k_page. */
    reset_events();
    leaf = (struct user_resident_leaf){
        .va = 0x401000ULL,
        .pa = pa,
        .span = 0x1000u,
        .state = USER_RESIDENT_STASHED,
        .owner = USER_RESIDENT_EXCLUSIVE,
    };
    assert_eq(user_resident_release(&leaf, NULL), 0);
    assert_eq(g_free_4k_calls, 1);
    assert_eq(g_last_free_4k_pa, pa);
    assert_leaf_cleared(&leaf);

    /* 3. Exclusive 2 MiB: one free_2m callback. */
    reset_events();
    leaf = (struct user_resident_leaf){
        .va = 0x400000ULL,
        .pa = pa,
        .span = 0x200000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_EXCLUSIVE,
    };
    assert_eq(user_resident_release(&leaf, record_free_2m), 0);
    assert_eq(g_free_2m_calls, 1);
    assert_eq(g_last_free_2m_pa, pa);
    assert_eq(g_free_4k_calls, 0);
    assert_eq(g_cow_release_calls, 0);
    assert_leaf_cleared(&leaf);

    /* 4. COW 2 -> 1: pmm_cow_release only, no free. */
    reset_events();
    g_cow_release_last = false;
    leaf = (struct user_resident_leaf){
        .va = 0x402000ULL,
        .pa = pa,
        .span = 0x1000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_COW,
    };
    assert_eq(user_resident_release(&leaf, record_free_2m), 0);
    assert_eq(g_cow_release_calls, 1);
    assert_eq(g_last_cow_pa, pa);
    assert_eq(g_free_4k_calls, 0);
    assert_eq(g_free_2m_calls, 0);
    assert_leaf_cleared(&leaf);

    /* 5. COW 1 -> 0: pmm_cow_release + free_4k_page. */
    reset_events();
    g_cow_release_last = true;
    leaf = (struct user_resident_leaf){
        .va = 0x403000ULL,
        .pa = pa,
        .span = 0x1000u,
        .state = USER_RESIDENT_STASHED,
        .owner = USER_RESIDENT_COW,
    };
    assert_eq(user_resident_release(&leaf, record_free_2m), 0);
    assert_eq(g_cow_release_calls, 1);
    assert_eq(g_last_cow_pa, pa);
    assert_eq(g_free_4k_calls, 1);
    assert_eq(g_last_free_4k_pa, pa);
    assert_eq(g_free_2m_calls, 0);
    assert_leaf_cleared(&leaf);

    /* 6. Device (4 KiB and 2 MiB) & Backing (4 KiB): zero PMM actions. */
    reset_events();
    leaf = (struct user_resident_leaf){
        .va = 0x404000ULL,
        .pa = pa,
        .span = 0x1000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_DEVICE,
    };
    assert_eq(user_resident_release(&leaf, record_free_2m), 0);
    assert_eq(g_free_4k_calls, 0);
    assert_eq(g_free_2m_calls, 0);
    assert_eq(g_cow_release_calls, 0);
    assert_leaf_cleared(&leaf);

    leaf = (struct user_resident_leaf){
        .va = 0x400000ULL,
        .pa = pa,
        .span = 0x200000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_DEVICE,
    };
    assert_eq(user_resident_release(&leaf, NULL), 0);
    assert_eq(g_free_4k_calls, 0);
    assert_eq(g_free_2m_calls, 0);
    assert_eq(g_cow_release_calls, 0);
    assert_leaf_cleared(&leaf);

    leaf = (struct user_resident_leaf){
        .va = 0x405000ULL,
        .pa = pa,
        .span = 0x1000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_BACKING,
    };
    assert_eq(user_resident_release(&leaf, record_free_2m), 0);
    assert_eq(g_free_4k_calls, 0);
    assert_eq(g_free_2m_calls, 0);
    assert_eq(g_cow_release_calls, 0);
    assert_leaf_cleared(&leaf);
}

TEST_FUNC(test_invalid_snapshot_does_not_release) {
    const struct user_resident_leaf bad_cases[] = {
        /* stash 2 MiB */
        { .va = 0x400000ULL, .pa = 0x800000ULL, .span = 0x200000u,
          .state = USER_RESIDENT_STASHED, .owner = USER_RESIDENT_EXCLUSIVE },
        /* unaligned VA / PA */
        { .va = 0x400100ULL, .pa = 0x800000ULL, .span = 0x1000u,
          .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_EXCLUSIVE },
        { .va = 0x400000ULL, .pa = 0x801000ULL, .span = 0x200000u,
          .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_EXCLUSIVE },
        /* unrepresentable VA wraparound */
        { .va = 0xfffffffffffff000ULL, .pa = 0x800000ULL, .span = 0x1000u,
          .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_EXCLUSIVE },
        /* unknown state / owner */
        { .va = 0x400000ULL, .pa = 0x800000ULL, .span = 0x1000u,
          .state = (enum user_resident_state)99, .owner = USER_RESIDENT_EXCLUSIVE },
        { .va = 0x400000ULL, .pa = 0x800000ULL, .span = 0x1000u,
          .state = USER_RESIDENT_PRESENT, .owner = (enum user_resident_owner)99 },
        { .va = 0x400000ULL, .pa = 0x800000ULL, .span = 0x1000u,
          .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_NO_OWNER },
        /* absent with non-zero fields */
        { .va = 0x400000ULL, .pa = 0, .span = 0,
          .state = USER_RESIDENT_ABSENT, .owner = USER_RESIDENT_NO_OWNER },
        /* COW / BACKING 2 MiB */
        { .va = 0x400000ULL, .pa = 0x800000ULL, .span = 0x200000u,
          .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_COW },
        { .va = 0x400000ULL, .pa = 0x800000ULL, .span = 0x200000u,
          .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_BACKING },
    };

    for (size_t i = 0; i < sizeof(bad_cases) / sizeof(bad_cases[0]); i++) {
        reset_events();
        struct user_resident_leaf copy = bad_cases[i];
        assert_eq(user_resident_validate(&copy), -EINVAL);
        assert_eq(user_resident_release(&copy, record_free_2m), -EINVAL);
        assert_eq(g_free_4k_calls, 0);
        assert_eq(g_free_2m_calls, 0);
        assert_eq(g_cow_release_calls, 0);
        assert_true(memcmp(&copy, &bad_cases[i], sizeof(copy)) == 0);
    }

    assert_eq(user_resident_validate(NULL), -EINVAL);
    assert_eq(user_resident_release(NULL, record_free_2m), -EINVAL);

    /* Exclusive 2 MiB without free_2m callback -> -EINVAL, snapshot preserved. */
    reset_events();
    struct user_resident_leaf excl_2m = {
        .va = 0x400000ULL,
        .pa = 0x800000ULL,
        .span = 0x200000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_EXCLUSIVE,
    };
    struct user_resident_leaf saved = excl_2m;
    assert_eq(user_resident_release(&excl_2m, NULL), -EINVAL);
    assert_eq(g_free_4k_calls, 0);
    assert_eq(g_cow_release_calls, 0);
    assert_true(memcmp(&excl_2m, &saved, sizeof(excl_2m)) == 0);

    /* PMM refusal keeps snapshot intact. */
    reset_events();
    g_cow_release_rc = -EINVAL;
    struct user_resident_leaf cow_leaf = {
        .va = 0x400000ULL,
        .pa = 0x800000ULL,
        .span = 0x1000u,
        .state = USER_RESIDENT_PRESENT,
        .owner = USER_RESIDENT_COW,
    };
    saved = cow_leaf;
    assert_eq(user_resident_release(&cow_leaf, record_free_2m), -EINVAL);
    assert_eq(g_cow_release_calls, 1);
    assert_eq(g_free_4k_calls, 0);
    assert_true(memcmp(&cow_leaf, &saved, sizeof(cow_leaf)) == 0);
}

TEST_FUNC(test_keep_last_cow_reference) {
    const uint64_t pa = 0x800000ULL;

    /* 1 -> 0 in-place upgrade: put only, no free. */
    reset_events();
    g_cow_release_last = true;
    assert_eq(user_resident_cow_keep(pa), 0);
    assert_eq(g_cow_release_calls, 1);
    assert_eq(g_last_cow_pa, pa);
    assert_eq(g_free_4k_calls, 0);

    /* PMM refuses -> error, no free. */
    reset_events();
    g_cow_release_rc = -EINVAL;
    assert_true(user_resident_cow_keep(pa) < 0);
    assert_eq(g_cow_release_calls, 1);
    assert_eq(g_free_4k_calls, 0);

    /* PMM reports non-last -> error, no free. */
    reset_events();
    g_cow_release_rc = 0;
    g_cow_release_last = false;
    assert_true(user_resident_cow_keep(pa) < 0);
    assert_eq(g_cow_release_calls, 1);
    assert_eq(g_free_4k_calls, 0);
}


static void test_rss_classification(void) {
    struct user_resident_leaf l_absent = {0};
    assert_false(user_resident_leaf_is_rss(&l_absent));
    assert_eq(user_resident_leaf_rss_bytes(&l_absent), 0ULL);
    assert_false(user_resident_leaf_is_rss(NULL));
    assert_eq(user_resident_leaf_rss_bytes(NULL), 0ULL);

    struct user_resident_leaf l_excl4k = {
        .va = 0x400000ULL, .pa = 0x100000ULL,
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_EXCLUSIVE,
    };
    assert_true(user_resident_leaf_is_rss(&l_excl4k));
    assert_eq(user_resident_leaf_rss_bytes(&l_excl4k), 4096ULL);

    struct user_resident_leaf l_excl2m = {
        .va = 0x200000ULL, .pa = 0x400000ULL,
        .span = USER_RESIDENT_SPAN_2M,
        .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_EXCLUSIVE,
    };
    assert_true(user_resident_leaf_is_rss(&l_excl2m));
    assert_eq(user_resident_leaf_rss_bytes(&l_excl2m), 0x200000ULL);

    struct user_resident_leaf l_cow = {
        .va = 0x401000ULL, .pa = 0x101000ULL,
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_COW,
    };
    assert_true(user_resident_leaf_is_rss(&l_cow));
    assert_eq(user_resident_leaf_rss_bytes(&l_cow), 4096ULL);

    struct user_resident_leaf l_backing = {
        .va = 0x402000ULL, .pa = 0x102000ULL,
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_BACKING,
    };
    assert_true(user_resident_leaf_is_rss(&l_backing));
    assert_eq(user_resident_leaf_rss_bytes(&l_backing), 4096ULL);

    struct user_resident_leaf l_stashed = {
        .va = 0x403000ULL, .pa = 0x103000ULL,
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_STASHED, .owner = USER_RESIDENT_EXCLUSIVE,
    };
    assert_true(user_resident_leaf_is_rss(&l_stashed));
    assert_eq(user_resident_leaf_rss_bytes(&l_stashed), 4096ULL);

    struct user_resident_leaf l_dev4k = {
        .va = 0x404000ULL, .pa = 0x90000000ULL,
        .span = USER_RESIDENT_SPAN_4K,
        .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_DEVICE,
    };
    assert_false(user_resident_leaf_is_rss(&l_dev4k));
    assert_eq(user_resident_leaf_rss_bytes(&l_dev4k), 0ULL);

    struct user_resident_leaf l_dev2m = {
        .va = 0x600000ULL, .pa = 0x90200000ULL,
        .span = USER_RESIDENT_SPAN_2M,
        .state = USER_RESIDENT_PRESENT, .owner = USER_RESIDENT_DEVICE,
    };
    assert_false(user_resident_leaf_is_rss(&l_dev2m));
    assert_eq(user_resident_leaf_rss_bytes(&l_dev2m), 0ULL);
}

HOST_CASE(user_memory_helpers_suite, test_stack_writer_discontiguous_pages, NULL, test_stack_writer_discontiguous_pages, NULL);
HOST_CASE(user_memory_helpers_suite, test_stack_writer_bounds_and_lookup_failure, NULL, test_stack_writer_bounds_and_lookup_failure, NULL);
HOST_CASE(user_memory_helpers_suite, test_release_by_owner, NULL, test_release_by_owner, NULL);
HOST_CASE(user_memory_helpers_suite, test_invalid_snapshot_does_not_release, NULL, test_invalid_snapshot_does_not_release, NULL);
HOST_CASE(user_memory_helpers_suite, test_keep_last_cow_reference, NULL, test_keep_last_cow_reference, NULL);
HOST_CASE(user_memory_helpers_suite, test_rss_classification, NULL, test_rss_classification, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
