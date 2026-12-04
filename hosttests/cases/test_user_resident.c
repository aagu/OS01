/* @os01-test
 * id: test_user_resident
 * layer: host
 * subsystem: memory
 * timing: strict
 * tier: pr
 * link: user-resident
 * scenarios: [memory.user_resident.ownership]
 */
#include <test_framework.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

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

TEST_LIST_BEGIN
    TEST_ENTRY(test_release_by_owner),
    TEST_ENTRY(test_invalid_snapshot_does_not_release),
    TEST_ENTRY(test_keep_last_cow_reference),
    TEST_ENTRY(test_rss_classification),
TEST_LIST_END

int main(void) {
    RUN_ALL_TESTS();
    return (__test_stats.failed == 0) ? 0 : 1;
}
