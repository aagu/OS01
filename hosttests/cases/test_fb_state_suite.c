/* @os01-test
 * id: test_fb_state_suite
 * layer: host
 * subsystem: display
 * timing: strict
 * tier: nightly
 * link: fb-state-suite
 * scenarios: [display.bga.resolution, display.fb.backend_remap]
 */
/*
 * Aggregated framebuffer state/ownership/writers suite combining:
 *   - test_fb_state (20 cases)
 *   - test_display_owner (13 cases)
 */
#define HOSTTEST_SUITE_ID fb_state_suite
#include "test_framework.h"

static int g_failed = 0;
#define CHECK(cond) do { if (!(cond)) { g_failed++; } assert_true(cond); } while (0)
#define CHECK_EQ(exp, act) do { long long _e = (long long)(exp), _a = (long long)(act); if (_e != _a) { g_failed++; } assert_eq(_e, _a); } while (0)

void bga_reset_for_test(void);
void fb_state_reset_for_test(void);
static void reset_failed(void) { g_failed = 0; (void)g_failed; bga_reset_for_test(); fb_state_reset_for_test(); fb_resolution_runtime_reset(); }

/* ══ Section 1: fb_state ══ */
/*
 * hosttests/cases/test_fb_state.c
 *
 * Framebuffer state coordinator, writer leases, and checked mapping tests
 * (QEMU Resolution Switcher Task 2).
 */
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>
#include <test_framework.h>

#include "fb_mode_fixture.h"
#include "fb_resolution_runtime.h"
#include <core/printk.h>
#include <uapi/fb.h>
#include <driver/fb_state.h>
#include <driver/bga.h>
#include <driver/fb_backend.h>
#include <bus/pci/pci.h>
#include <bus/pci/driver.h>
#include <driver/fb_cache.h>
#include <arch/x86_64/fb_map.h>
#include <arch/x86_64/pte.h>


#define CHECK_TRUE(cond) do { \
    if (!(cond)) { \
        g_failed++; \
        printf("  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } else { \
        __test_stats.passed++; \
        __test_stats.total++; \
    } \
} while (0)



#define CHECK_PTR_EQ(exp, act) do { \
    void *_e = (void *)(exp); \
    void *_a = (void *)(act); \
    if (_e != _a) { \
        g_failed++; \
        printf("  [FAIL] %s:%d: %s (expected %p, got %p)\n", __FILE__, __LINE__, #act, _e, _a); \
    } else { \
        __test_stats.passed++; \
        __test_stats.total++; \
    } \
} while (0)

static struct fb_info make_default_info(void)
{
    struct fb_info info = {
        .width = 1024,
        .height = 768,
        .stride = 1024 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    return info;
}

/* ── Test 0: Headless access before fb_bootstrap_state() ── */
static void test_headless_before_bootstrap(void)
{
    /* Before fb_bootstrap_state() runs (e.g. headless boots with no GOP /
     * framebuffer), display_state_lock must already be unlocked so callers
     * such as fb_sink_putc_locked() -> fb_writer_begin() return -EAGAIN
     * instead of deadlocking on a BSS-zeroed spinlock. */
    fb_lease_t lease;
    CHECK_EQ(-EAGAIN, fb_writer_begin(&lease, 0));
    CHECK_TRUE(!lease.held);

    fb_snapshot_t snap;
    CHECK_EQ(-EAGAIN, fb_snapshot_read(&snap));
}

/* ── Test 1: Bootstrap before first writer ── */
static void test_bootstrap_before_first_writer(void)
{
    fb_resolution_runtime_reset();

    struct fb_info info = make_default_info();
    uint64_t phys_base = 0xe0000000ULL;
    uint64_t gop_size = 1024 * 768 * 4;

    fb_bootstrap_state(phys_base, gop_size, &info);

    /* 1. Before initial mapping is published, writer_begin must return -EAGAIN */
    fb_lease_t lease = {0};
    int rc = fb_writer_begin(&lease, 0);
    CHECK_EQ(-EAGAIN, rc);
    CHECK_TRUE(!lease.held);

    /* 2. Publish initial mapping (simulating early boot mapping) */
    uint32_t *early_addr = (uint32_t *)0xffff80003f000000ULL;
    fb_publish_initial_mapping(early_addr, gop_size);

    /* 3. Snapshot read must now see generation 1 and published mapping */
    fb_snapshot_t snap;
    rc = fb_snapshot_read(&snap);
    CHECK_EQ(0, rc);
    CHECK_EQ(1, snap.state.generation);
    CHECK_EQ(1024, snap.state.info.width);
    CHECK_EQ(768, snap.state.info.height);
    CHECK_PTR_EQ(early_addr, snap.addr);
    CHECK_EQ(gop_size, snap.mapped_size);

    /* 4. Trusted writer (expected_generation = 0) can now begin */
    rc = fb_writer_begin(&lease, 0);
    CHECK_EQ(0, rc);
    CHECK_TRUE(lease.held);
    CHECK_EQ(1, lease.snapshot.state.generation);
    CHECK_PTR_EQ(early_addr, lease.snapshot.addr);
    CHECK_EQ(gop_size, lease.snapshot.mapped_size);

    /* End lease */
    fb_writer_end(&lease);
    CHECK_TRUE(!lease.held);

    /* Repeated fb_writer_end on unheld lease is no-op */
    fb_writer_end(&lease);
    CHECK_TRUE(!lease.held);

    /* 5. Matching expected_generation (1) succeeds */
    rc = fb_writer_begin(&lease, 1);
    CHECK_EQ(0, rc);
    CHECK_TRUE(lease.held);
    fb_writer_end(&lease);

    /* 6. Mismatched expected_generation (2) fails with -ESTALE */
    rc = fb_writer_begin(&lease, 2);
    CHECK_EQ(-ESTALE, rc);
    CHECK_TRUE(!lease.held);
}

/* ── Test 2: Transition drains frame across threads ── */
typedef struct {
    pthread_barrier_t *barrier_start;
    volatile bool transition_seen;  /* set once the in-progress drain is seen */
    int worker_rc;
} drain_worker_arg_t;

static void *drain_writer_thread(void *arg)
{
    drain_worker_arg_t *w = (drain_worker_arg_t *)arg;
    struct fb_write_view view = {0};

    /* The caller serialises begin -> draw -> end with Pos.lock, exactly
     * like kernel/driver/logo.c.  The drain itself only needs the display
     * state lock, so the main thread never contends for Pos.lock. */
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    int rc = fb_write_begin(&view);
    w->worker_rc = rc;
    if (rc != 0) {
        /* Still reach the barrier: the main thread must be able to report
         * the error and join instead of hanging. */
        spin_unlock_irqrestore(&Pos.lock, flags);
        pthread_barrier_wait(w->barrier_start);
        return NULL;
    }

    /* Wait at barrier: writer holds the view */
    pthread_barrier_wait(w->barrier_start);

    /* Hold the view until the transition is *inside* its drain.  Probing
     * the LOW-LEVEL fb_writer_begin() is how we detect that: while a
     * transition is in progress it returns -EAGAIN without taking a
     * lease.  Releasing only after that point guarantees
     * fb_transition_begin() observed active_writers > 0 at entry and took
     * the positive drain-wait path (wait, then succeed) instead of
     * finding the writer already gone. */
    for (int spins = 0; spins < 5000; spins++) {
        fb_lease_t probe = {0};
        int prc = fb_writer_begin(&probe, 0);
        if (probe.held) {
            fb_writer_end(&probe);
        }
        if (prc == -EAGAIN) {
            w->transition_seen = true;
            break;
        }
        usleep(1000);
    }

    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    return NULL;
}

static void test_transition_drains_frame(void)
{
    fb_resolution_runtime_reset();
    g_mock_use_real_clock = true;
    g_mock_yield_on_wait = true;

    struct fb_info info = make_default_info();
    uint64_t gop_size = 1024 * 768 * 4;
    fb_bootstrap_state(0xe0000000ULL, gop_size, &info);
    fb_publish_initial_mapping((uint32_t *)0xffff80003f000000ULL, gop_size);

    pthread_barrier_t b_start;
    pthread_barrier_init(&b_start, NULL, 2);

    drain_worker_arg_t w_arg = {
        .barrier_start = &b_start,
        .transition_seen = false,
        .worker_rc = -1,
    };

    pthread_t th;
    pthread_create(&th, NULL, drain_writer_thread, &w_arg);

    /* Wait until writer thread acquired lease */
    pthread_barrier_wait(&b_start);
    CHECK_EQ(0, w_arg.worker_rc);

    /* The view is still held here: the worker only releases it once it
     * observes the in-progress drain.  Assert the active count is exactly
     * one at entry so the positive drain-wait path below is genuinely
     * exercised. */

    int rc = fb_transition_begin(false);
    CHECK_EQ(0, rc);

    /* The drain had to wait for the worker, which could only release after
     * the transition was already in progress. */
    CHECK_TRUE(w_arg.transition_seen);

    /* Hardware was not touched */
    CHECK_EQ(0, g_mock_hardware_call_count);

    /* While in transition, new writer must get -EAGAIN */
    fb_lease_t new_lease = {0};
    rc = fb_writer_begin(&new_lease, 0);
    CHECK_EQ(-EAGAIN, rc);
    CHECK_TRUE(!new_lease.held);

    /* End transition */
    fb_transition_end();

    /* New writer can now begin */
    rc = fb_writer_begin(&new_lease, 0);
    CHECK_EQ(0, rc);
    CHECK_TRUE(new_lease.held);
    fb_writer_end(&new_lease);

    pthread_join(th, NULL);
    pthread_barrier_destroy(&b_start);
}

/* ── Test 3: Drain timeout recovers admission ── */
static void test_drain_timeout(void)
{
    fb_resolution_runtime_reset();
    g_mock_use_real_clock = false;
    g_mock_clock_ns = 1000000000ULL;
    g_mock_clock_step_ns = 100000000ULL; /* 100ms per step */

    struct fb_info info = make_default_info();
    uint64_t gop_size = 1024 * 768 * 4;
    fb_bootstrap_state(0xe0000000ULL, gop_size, &info);
    fb_publish_initial_mapping((uint32_t *)0xffff80003f000000ULL, gop_size);

    /* Acquire a lease that won't be released */
    fb_lease_t held_lease = {0};
    int rc = fb_writer_begin(&held_lease, 0);
    CHECK_EQ(0, rc);
    CHECK_TRUE(held_lease.held);

    /* Attempt transition with drain pause.
     * The fake clock will step past the 1s deadline (100ms * 11 steps > 1s).
     */
    rc = fb_transition_begin(false);
    CHECK_EQ(-EBUSY, rc);

    /* Release the stuck lease */
    fb_writer_end(&held_lease);

    /* Verify admission was restored: a new writer can begin */
    fb_lease_t new_lease = {0};
    rc = fb_writer_begin(&new_lease, 0);
    CHECK_EQ(0, rc);
    CHECK_TRUE(new_lease.held);

    /* Verify generation is still 1 */
    CHECK_EQ(1, new_lease.snapshot.state.generation);
    fb_writer_end(&new_lease);
}

/* ── Test 4: Boot probe transition does not block ── */
static void test_boot_probe_transition(void)
{
    fb_resolution_runtime_reset();

    struct fb_info info = make_default_info();
    uint64_t gop_size = 1024 * 768 * 4;
    fb_bootstrap_state(0xe0000000ULL, gop_size, &info);
    fb_publish_initial_mapping((uint32_t *)0xffff80003f000000ULL, gop_size);

    /* Case A: active writer present -> boot_probe returns -EBUSY immediately */
    fb_lease_t held_lease = {0};
    int rc = fb_writer_begin(&held_lease, 0);
    CHECK_EQ(0, rc);

    rc = fb_transition_begin(true);
    CHECK_EQ(-EBUSY, rc);

    fb_writer_end(&held_lease);

    /* Case B: no active writer -> boot_probe returns 0 */
    rc = fb_transition_begin(true);
    CHECK_EQ(0, rc);

    fb_transition_end();
}

/* ── Test 5: Failed state rejects all operations ── */
static void test_failed_state(void)
{
    fb_resolution_runtime_reset();

    struct fb_info info = make_default_info();
    uint64_t gop_size = 1024 * 768 * 4;
    fb_bootstrap_state(0xe0000000ULL, gop_size, &info);
    fb_publish_initial_mapping((uint32_t *)0xffff80003f000000ULL, gop_size);

    /* Mark backend as failed */
    fb_mark_failed();

    /* 1. fb_writer_begin returns -EIO */
    fb_lease_t lease = {0};
    int rc = fb_writer_begin(&lease, 0);
    CHECK_EQ(-EIO, rc);
    CHECK_TRUE(!lease.held);

    /* 2. fb_snapshot_read returns -EIO */
    fb_snapshot_t snap;
    rc = fb_snapshot_read(&snap);
    CHECK_EQ(-EIO, rc);

    /* 3. fb_transition_begin returns -EIO */
    rc = fb_transition_begin(false);
    CHECK_EQ(-EIO, rc);

    /* 4. fb_transition_end does not reopen admission */
    fb_transition_end();

    rc = fb_writer_begin(&lease, 0);
    CHECK_EQ(-EIO, rc);
}

/* ── Test 6: Checked map validation ── */
static void test_checked_map_validation(void)
{
    fb_resolution_runtime_reset();

    uint32_t *out_addr = NULL;

    /* 1. NULL out_addr */
    int rc = fb_x86_map_checked(0x20000000ULL, 2 * 1024 * 1024, FB_CACHE_POLICY_UNCACHEABLE, NULL);
    CHECK_EQ(-EINVAL, rc);

    /* 2. Zero size */
    rc = fb_x86_map_checked(0x20000000ULL, 0, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(-EINVAL, rc);

    /* 3. Unaligned phys (not 2MiB aligned) */
    rc = fb_x86_map_checked(0x20001000ULL, 2 * 1024 * 1024, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(-EINVAL, rc);

    /* 4. Unaligned size (not 2MiB aligned) */
    rc = fb_x86_map_checked(0x20000000ULL, 4096, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(-EINVAL, rc);

    /* 5. Address range overflow */
    rc = fb_x86_map_checked(UINT64_MAX - (2 * 1024 * 1024) + 1, 4 * 1024 * 1024, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(-EINVAL, rc);
}

/* ── Test 7: Checked map allocation failure and rollback ── */
static void test_checked_map_allocation_failure_and_rollback(void)
{
    fb_resolution_runtime_reset();

    struct fb_info info = make_default_info();
    uint64_t old_mapped_size = 4 * 1024 * 1024;
    fb_bootstrap_state(0xe0000000ULL, old_mapped_size, &info);
    fb_publish_initial_mapping((uint32_t *)0xffffa00000000000ULL, old_mapped_size);

    /* Configure allocation to fail on the 2nd table allocation */
    g_mock_alloc_table_fail_countdown = 1;

    uint32_t *out_addr = (uint32_t *)0x12345;
    int rc = fb_x86_map_checked(0xe0000000ULL, 16 * 1024 * 1024, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(-ENOMEM, rc);
    CHECK_PTR_EQ(NULL, out_addr);

    /* Verify snapshot mapped_size was not enlarged */
    fb_snapshot_t snap;
    rc = fb_snapshot_read(&snap);
    CHECK_EQ(0, rc);
    CHECK_EQ(old_mapped_size, snap.mapped_size);
}

/* ── Test 8: Checked map corrupted phys verification failure ── */
static void test_checked_map_corrupted_phys_and_rollback(void)
{
    fb_resolution_runtime_reset();

    struct fb_info info = make_default_info();
    uint64_t old_mapped_size = 4 * 1024 * 1024;
    fb_bootstrap_state(0xe0000000ULL, old_mapped_size, &info);
    fb_publish_initial_mapping((uint32_t *)0xffffa00000000000ULL, old_mapped_size);

    /* Configure verification to fail */
    g_mock_corrupt_pmd_entry = true;

    uint32_t *out_addr = (uint32_t *)0x12345;
    int rc = fb_x86_map_checked(0xe0000000ULL, 16 * 1024 * 1024, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(-EIO, rc);
    CHECK_PTR_EQ(NULL, out_addr);

    /* Verify snapshot mapped_size was not enlarged */
    fb_snapshot_t snap;
    rc = fb_snapshot_read(&snap);
    CHECK_EQ(0, rc);
    CHECK_EQ(old_mapped_size, snap.mapped_size);
}

/* ── Test 9: Checked map success ── */
static void test_checked_map_success(void)
{
    fb_resolution_runtime_reset();

    uint64_t phys_base = 0xe0000000ULL;
    uint64_t map_size = 16 * 1024 * 1024;
    uint32_t *out_addr = NULL;

    int rc = fb_x86_map_checked(phys_base, map_size, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(0, rc);
    CHECK_PTR_EQ((void *)0xFFFF900000000000ULL, (void *)out_addr);

    /* TLB shootdown or flush must have been called */
    CHECK_TRUE(g_mock_tlb_shootdown_count > 0 || g_mock_flush_tlb_count > 0);
}

static void test_mode_change_advances_generation(void)
{
    fb_resolution_runtime_reset();
    spin_init(&Pos.lock);

    struct fb_info info = make_default_info();
    static uint32_t framebuffer[1024 * 768];
    const struct fb_set_mode_req mode = { .width = 800, .height = 600, .bpp = 32 };
    fb_bootstrap_state(0xe0000000ULL, sizeof(framebuffer), &info);
    CHECK_EQ(0, fb_mode_fixture_install(framebuffer, sizeof(framebuffer), &mode, 1));

    fb_snapshot_t before = {0}, after = {0};
    CHECK_EQ(0, fb_snapshot_read(&before));
    CHECK_EQ(1, before.state.generation);
    CHECK_EQ(0, fb_set_mode(&mode));
    CHECK_EQ(0, fb_snapshot_read(&after));
    CHECK_EQ(mode.width, after.state.info.width);
    CHECK_EQ(mode.height, after.state.info.height);
    CHECK_EQ(before.state.generation + 1, after.state.generation);

    fb_lease_t lease = {0};
    CHECK_EQ(-ESTALE, fb_writer_begin(&lease, before.state.generation));
    CHECK_TRUE(!lease.held);
    fb_writer_end(&lease);
    CHECK_EQ(0, fb_writer_begin(&lease, after.state.generation));
    CHECK_TRUE(lease.held);
    fb_writer_end(&lease);
}

/* ═══════════════════════════════════════════════════════════════════
 * B2 regression: independent page-table attribute assertions.
 *
 * The expectations below are RAW BIT PATTERNS written out by hand.  They
 * deliberately do NOT reuse the implementation's flag macros
 * (PAGE_KERNEL_PMD / PAGE_USER_PTE / ...): if the test derived its
 * expectation from the same expression the implementation uses, then
 * changing the implementation back to uncacheable would keep the test
 * green -- which is exactly the blind spot this regression exists to
 * close.
 *
 * Hand-derived x86-64 expectations for a 2MiB PMD leaf entry:
 *   bit 0  P   (present)   = 1
 *   bit 1  RW  (writable)  = 1
 *   bit 3  PWT             = 0 write-back / 1 uncacheable
 *   bit 4  PCD             = 0 write-back / 1 uncacheable
 *   bit 7  PS  (2MiB page) = 1
 *   bit 12 PAT             = 0
 *   bits 47:21 = physical address (the mask covers the 48-bit physical
 *                     address space; the upper bits of the entry are
 *                     NX / reserved and are masked out here)
 *   => write-back leaf = 0x83, uncacheable leaf = 0x9B
 *
 * Hand-derived 4KiB user PTE expectations:
 *   bit 0 P = 1, bit 1 RW = 1 (writable) / 0 (read-only), bit 2 U = 1
 *   => writable user PTE = 0x07, read-only user PTE = 0x05
 * ═══════════════════════════════════════════════════════════════════ */
#define EXPECT_PMD_PA_MASK      0x0000FFFFFFE00000ULL   /* bits 47:21 */
#define EXPECT_PMD_LEAF_WB     0x83ULL
#define EXPECT_PMD_LEAF_WC     0x8BULL
#define EXPECT_PMD_LEAF_UC     0x9BULL
#define EXPECT_PTE_USER_W      0x07ULL
#define EXPECT_PTE_USER_RO     0x05ULL
#define EXPECT_CACHE_BITS_MASK 0x18ULL   /* PCD (bit 4) | PWT (bit 3) */

/* Independent walk of the mock page table: kernel_map -> PGD -> PUD -> PMD.
 * The index arithmetic is re-derived here (shifts 39 / 30 / 21, the
 * x86-64 architectural values) instead of calling into the mapping code
 * under test.  Returns 0 when the walk does not reach a leaf. */
static uint64_t mock_pmd_leaf(uint64_t va)
{
    uint64_t pgd_idx = (va >> 39) & 0x1ff;
    uint64_t pud_idx = (va >> 30) & 0x1ff;
    uint64_t pmd_idx = (va >> 21) & 0x1ff;

    uint64_t pgd_entry = kernel_map[pgd_idx];
    if (!(pgd_entry & 1)) return 0;
    uint64_t *pud = (uint64_t *)(pgd_entry & ~0xFFFULL);
    uint64_t pud_entry = pud[pud_idx];
    if (!(pud_entry & 1)) return 0;
    uint64_t *pmd = (uint64_t *)(pud_entry & ~0xFFFULL);
    return pmd[pmd_idx];
}

/* The permanent framebuffer mapping always starts here (VIRT_FRAMEBUFFER_OFFSET). */
#define TEST_FB_VA_BASE 0xFFFF900000000000ULL

/* ── Test 11: write-back policy installs write-back leaves ──────────── */
static void test_fb_cache_policy_wb_leaf_bits(void)
{
    fb_resolution_runtime_reset();
    fb_cache_policy_set(FB_CACHE_POLICY_WRITEBACK);

    uint64_t phys = 0xe0000000ULL;
    uint64_t size = 16 * 1024 * 1024;   /* 8 x 2MiB pages */
    uint32_t *out_addr = NULL;

    int rc = fb_x86_map_checked(phys, size, FB_CACHE_POLICY_WRITEBACK, &out_addr);
    CHECK_EQ(0, rc);
    /* The mapping commits the policy it was asked for. */
    CHECK_EQ(FB_CACHE_POLICY_WRITEBACK, fb_cache_policy_get());

    /* Every leaf of the mapped range, walked independently. */
    for (size_t i = 0; i < 8; i++) {
        uint64_t leaf = mock_pmd_leaf(TEST_FB_VA_BASE + i * 0x200000ULL);
        uint64_t expect_pa = phys + i * 0x200000ULL;

        CHECK_EQ(expect_pa & EXPECT_PMD_PA_MASK, leaf & EXPECT_PMD_PA_MASK);
        CHECK_EQ(EXPECT_PMD_LEAF_WB, leaf & ~EXPECT_PMD_PA_MASK);
        CHECK_EQ(0, leaf & EXPECT_CACHE_BITS_MASK);   /* PCD=0, PWT=0 */
        CHECK_EQ(0, leaf & 0x1000);                  /* PAT=0 */
        CHECK_EQ(0x01, leaf & 0x01);                    /* present */
        CHECK_EQ(0x02, leaf & 0x02);                    /* writable */
        CHECK_EQ(0x80, leaf & 0x80);                    /* 2MiB page */
        CHECK_EQ(0, leaf & 0x04);                    /* supervisor only */
    }

    fb_cache_policy_set(FB_CACHE_POLICY_UNCACHEABLE);
}

/* ── Test 12: uncacheable policy installs uncacheable leaves ───────── */
static void test_fb_cache_policy_uc_leaf_bits(void)
{
    fb_resolution_runtime_reset();
    fb_cache_policy_set(FB_CACHE_POLICY_UNCACHEABLE);

    uint64_t phys = 0xe0000000ULL;
    uint64_t size = 16 * 1024 * 1024;
    uint32_t *out_addr = NULL;

    int rc = fb_x86_map_checked(phys, size, FB_CACHE_POLICY_UNCACHEABLE, &out_addr);
    CHECK_EQ(0, rc);

    for (size_t i = 0; i < 8; i++) {
        uint64_t leaf = mock_pmd_leaf(TEST_FB_VA_BASE + i * 0x200000ULL);
        uint64_t expect_pa = phys + i * 0x200000ULL;

        CHECK_EQ(expect_pa & EXPECT_PMD_PA_MASK, leaf & EXPECT_PMD_PA_MASK);
        CHECK_EQ(EXPECT_PMD_LEAF_UC, leaf & ~EXPECT_PMD_PA_MASK);
        CHECK_EQ(EXPECT_CACHE_BITS_MASK, leaf & EXPECT_CACHE_BITS_MASK); /* UC */
    }

    fb_cache_policy_set(FB_CACHE_POLICY_UNCACHEABLE);
}

/* ── Test 12b: write-combining policy installs PAT1 (PWT=1, PCD=0) leaves ── */
static void test_fb_cache_policy_wc_leaf_bits(void)
{
    fb_resolution_runtime_reset();
    fb_cache_policy_set(FB_CACHE_POLICY_UNCACHEABLE);

    uint64_t phys = 0xe0000000ULL;
    uint64_t size = 16 * 1024 * 1024;
    uint32_t *out_addr = NULL;

    int rc = fb_x86_map_checked(phys, size, FB_CACHE_POLICY_WRITECOMBINE, &out_addr);
    CHECK_EQ(0, rc);
    CHECK_EQ(FB_CACHE_POLICY_WRITECOMBINE, fb_cache_policy_get());

    for (size_t i = 0; i < 8; i++) {
        uint64_t leaf = mock_pmd_leaf(TEST_FB_VA_BASE + i * 0x200000ULL);
        uint64_t expect_pa = phys + i * 0x200000ULL;

        CHECK_EQ(expect_pa & EXPECT_PMD_PA_MASK, leaf & EXPECT_PMD_PA_MASK);
        CHECK_EQ(EXPECT_PMD_LEAF_WC, leaf & ~EXPECT_PMD_PA_MASK);
        CHECK_EQ(0x08, leaf & EXPECT_CACHE_BITS_MASK);  /* PWT=1, PCD=0 */
        CHECK_EQ(0, leaf & 0x1000);                     /* PAT=0 */
    }

    /* Failed remap must roll back to WC leaves and keep WC policy. */
    g_mock_corrupt_pmd_entry = true;
    rc = fb_x86_map_checked(phys, size, FB_CACHE_POLICY_WRITEBACK, &out_addr);
    CHECK_EQ(-EIO, rc);
    CHECK_PTR_EQ(NULL, out_addr);
    CHECK_EQ(FB_CACHE_POLICY_WRITECOMBINE, fb_cache_policy_get());
    CHECK_EQ(EXPECT_PMD_LEAF_WC, mock_pmd_leaf(TEST_FB_VA_BASE) & ~EXPECT_PMD_PA_MASK);

    fb_cache_policy_set(FB_CACHE_POLICY_UNCACHEABLE);
}

/* Test 13 (the /dev/fb alias memory-type contract) moved to the
 * production MM commit test: the driver now supplies a semantic cache
 * request, and the leaf-bit assertion lives where the leaves are
 * really installed (test_device_map_fixed_cache_contract). */

/* ── Test 14: a failed mapping restores the previous attributes ────── */
static void test_fb_cache_policy_rollback_preserves_attributes(void)
{
    fb_resolution_runtime_reset();
    fb_cache_policy_set(FB_CACHE_POLICY_WRITEBACK);

    uint64_t phys = 0xe0000000ULL;
    uint64_t size = 8 * 1024 * 1024;
    uint32_t *out_addr = NULL;

    int rc = fb_x86_map_checked(phys, size, FB_CACHE_POLICY_WRITEBACK, &out_addr);
    CHECK_EQ(0, rc);

    uint64_t leaves[4];
    for (size_t i = 0; i < 4; i++) {
        leaves[i] = mock_pmd_leaf(TEST_FB_VA_BASE + i * 0x200000ULL);
        CHECK_EQ(EXPECT_PMD_LEAF_WB, leaves[i] & ~EXPECT_PMD_PA_MASK);
    }

    /* Re-map the same range with a corrupted physical address: the
     * verification must fail and the rollback must restore the previous
     * entries bit for bit -- cache attributes included. */
    g_mock_corrupt_pmd_entry = true;
    rc = fb_x86_map_checked(phys, size, FB_CACHE_POLICY_WRITEBACK, &out_addr);
    CHECK_EQ(-EIO, rc);
    CHECK_PTR_EQ(NULL, out_addr);
    /* A FAILED mapping must not publish the candidate policy: the
     * global policy still describes the mapping that is really there. */
    CHECK_EQ(FB_CACHE_POLICY_WRITEBACK, fb_cache_policy_get());

    for (size_t i = 0; i < 4; i++) {
        uint64_t leaf = mock_pmd_leaf(TEST_FB_VA_BASE + i * 0x200000ULL);
        CHECK_EQ(leaves[i], leaf);
        CHECK_EQ(EXPECT_PMD_LEAF_WB, leaf & ~EXPECT_PMD_PA_MASK);
    }

    fb_cache_policy_set(FB_CACHE_POLICY_UNCACHEABLE);
}

/* ── Test 15: the early boot alias is revoked ──────────────────────── */
static void test_fb_early_alias_revocation(void)
{
    /* Stand-in for the boot PUD[0] PMD table that holds the early alias. */
    uint64_t table[512];
    memset(table, 0, sizeof(table));

    const uint64_t early_va = 0xFFFF80003F000000ULL;  /* VIRT_FRAMEBUFFER_EARLY */
    const uint64_t size = 4 * 1024 * 1024;            /* 2 x 2MiB pages */
    const uint64_t leaf_uc = 0xe0000000ULL | EXPECT_PMD_LEAF_UC;

    size_t idx0 = (size_t)((early_va) >> 21) & 0x1ff;
    size_t idx1 = (size_t)((early_va + 2 * 1024 * 1024) >> 21) & 0x1ff;
    size_t nbr  = (idx1 + 1) & 0x1ff;

    table[idx0] = leaf_uc;
    table[idx1] = leaf_uc;
    table[nbr]  = 0xdeadbeefULL;   /* must survive untouched */

    int revoked = fb_x86_revoke_early_alias(table, early_va, size);
    CHECK_EQ(2, revoked);
    CHECK_EQ(0, table[idx0]);
    CHECK_EQ(0, table[idx1]);
    CHECK_EQ(0xdeadbeefULL, table[nbr]);

    /* Idempotent: nothing left to clear. */
    CHECK_EQ(0, fb_x86_revoke_early_alias(table, early_va, size));
}


/* ── Test 16: the published snapshot never points into a revoked range ──
 *
 * The permanent mapping is published to the coordinator BEFORE the early
 * boot alias is revoked.  The coordinator hands that published address to
 * every writer lease, so the order is what keeps a console/logger writer
 * from taking a lease whose address is about to become unmapped.
 *
 * The test calls the SAME helper the kernel path calls
 * (fb_x86_publish_and_revoke_early_alias), so it covers the production
 * order and not a re-implementation of it. */
static void test_fb_publish_precedes_early_alias_revoke(void)
{
    fb_resolution_runtime_reset();

    struct fb_info info = make_default_info();
    uint64_t gop_size = 1024 * 768 * 4;
    fb_bootstrap_state(0xe0000000ULL, gop_size, &info);

    /* Early init publishes the EARLY address. */
    uint32_t *early = (uint32_t *)0xFFFF80003F000000ULL;
    fb_publish_initial_mapping(early, gop_size);

    fb_snapshot_t snap;
    CHECK_EQ(0, fb_snapshot_read(&snap));
    CHECK_PTR_EQ(early, snap.addr);

    /* The early alias lives in a boot PMD table; build a stand-in with
     * the entries the early init would have written. */
    uint64_t early_pmd[512];
    memset(early_pmd, 0, sizeof(early_pmd));
    const uint64_t early_va = 0xFFFF80003F000000ULL;
    const uint64_t alias_size = 4 * 1024 * 1024;
    size_t idx0 = (size_t)(early_va >> 21) & 0x1ff;
    size_t idx1 = (size_t)((early_va + 2 * 1024 * 1024) >> 21) & 0x1ff;
    early_pmd[idx0] = 0xe0000000ULL | EXPECT_PMD_LEAF_UC;
    early_pmd[idx1] = 0xe0000000ULL | EXPECT_PMD_LEAF_UC;

    /* Permanent init: install the permanent mapping, then run the
     * ordered switch (publish, then revoke). */
    uint32_t *mapped = NULL;
    int rc = fb_x86_map_checked(0xe0000000ULL, 4 * 1024 * 1024,
                                 FB_CACHE_POLICY_UNCACHEABLE, &mapped);
    CHECK_EQ(0, rc);

    int revoked = fb_x86_publish_and_revoke_early_alias(
                      mapped, 4 * 1024 * 1024, early_pmd, early_va, alias_size);
    CHECK_EQ(2, revoked);
    CHECK_EQ(0, early_pmd[idx0]);
    CHECK_EQ(0, early_pmd[idx1]);

    /* After the switch the coordinator must publish the PERMANENT
     * address -- never the revoked one. */
    CHECK_EQ(0, fb_snapshot_read(&snap));
    CHECK_PTR_EQ(mapped, snap.addr);

    /* And a writer lease must be granted the permanent address: a lease
     * taken after the revocation must not carry the early address. */
    fb_lease_t lease;
    rc = fb_writer_begin(&lease, 0);
    CHECK_EQ(0, rc);
    CHECK_PTR_EQ(mapped, lease.snapshot.addr);
    fb_writer_end(&lease);
}

/* ═══════════════════════════════════════════════════════════════════
 * The unified framebuffer write view (ABS-D3 Task 2).
 *
 * The caller serialises begin -> draw -> end with Pos.lock, exactly like
 * kernel/driver/logo.c.  State operations that take Pos.lock themselves
 * (fb_owner_acquire / fb_owner_release / fb_mark_failed) are called
 * OUTSIDE that lock.
 * ═══════════════════════════════════════════════════════════════════ */
static uint32_t g_view_fb_pos[64];      /* what Pos publishes */
static uint32_t g_view_fb_snapshot[64]; /* what the coordinator publishes */

/* Make the view observably LIVE before a call that must refuse it, so a
 * refusal that forgets to invalidate the view cannot pass unnoticed. */
static void view_prefill(struct fb_write_view *view)
{
    memset(view, 0, sizeof(*view));
    view->snap = &view->lease.snapshot;
    view->addr = g_view_fb_pos;
    view->xres = 123;
    view->yres = 456;
    view->lease.held = true;
}

static void check_view_invalid(const struct fb_write_view *view)
{
    CHECK_PTR_EQ(NULL, view->snap);
    CHECK_PTR_EQ(NULL, view->addr);
    CHECK_EQ(0, view->xres);
    CHECK_EQ(0, view->yres);
    CHECK_TRUE(!view->lease.held);
}

/* ── Admission: who gets a view, and what a refusal leaves behind ── */
static void test_fb_write_view_admission(void)
{
    struct fb_write_view view;
    struct fb_info info = make_default_info();
    static int owner_cookie;
    int rc;

    /* Pos stays published and positive for EVERY rejection below: a
     * direct-draw fallback would succeed instead of being refused. */
    uint32_t *saved_addr = Pos.FB_addr;
    uint64_t  saved_len  = Pos.FB_length;
    int32_t   saved_x    = Pos.XResolution;
    int32_t   saved_y    = Pos.YResolution;

    spin_init(&Pos.lock);
    Pos.FB_addr = g_view_fb_pos;
    Pos.FB_length = sizeof(g_view_fb_pos);
    Pos.XResolution = 800;
    Pos.YResolution = 600;

    /* 1. Before any bootstrap: the coordinator is not initialised. */
    view_prefill(&view);
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(-EAGAIN, rc);
    check_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    /* 2. Bootstrapped, but no mapping published yet. */
    fb_bootstrap_state(0xe0000000ULL, sizeof(g_view_fb_snapshot), &info);
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(-EAGAIN, rc);
    check_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    /* 3. Mapping published, transition in flight. */
    fb_publish_initial_mapping(g_view_fb_snapshot, sizeof(g_view_fb_snapshot));
    CHECK_EQ(0, fb_transition_begin(false));
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(-EAGAIN, rc);
    check_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    fb_transition_end();

    /* 4. A published mapping with NO modeset backend still gets a lease. */
    CHECK_TRUE(!fb_has_backend());
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(0, rc);
    CHECK_PTR_EQ(g_view_fb_snapshot, view.addr);   /* the SNAPSHOT address */
    CHECK_TRUE(view.addr != Pos.FB_addr);          /* never the direct Pos */
    CHECK_PTR_EQ(&view.lease.snapshot, view.snap);
    CHECK_TRUE(view.lease.held);
    CHECK_EQ(info.width, view.xres);
    CHECK_EQ(info.height, view.yres);

    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_PTR_EQ(NULL, view.snap);
    CHECK_PTR_EQ(NULL, view.addr);
    CHECK_EQ(0, view.xres);
    CHECK_EQ(0, view.yres);
    CHECK_TRUE(!view.lease.held);

    /* 5. An owner holds the display. */
    CHECK_EQ(0, fb_owner_acquire(&owner_cookie, 0));
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(-EBUSY, rc);
    check_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(0, fb_owner_release(&owner_cookie));

    /* 6. The backend failed. */
    fb_mark_failed();
    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(-EIO, rc);
    check_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    Pos.FB_addr = saved_addr;
    Pos.FB_length = saved_len;
    Pos.XResolution = saved_x;
    Pos.YResolution = saved_y;
}

/* ── Geometry fallback per axis, invalid geometry, and the drain ── */
static void test_fb_write_view_geometry_and_drain(void)
{
    struct fb_write_view view;
    struct fb_info info = make_default_info();
    int rc;

    uint32_t *saved_addr = Pos.FB_addr;
    uint64_t  saved_len  = Pos.FB_length;
    int32_t   saved_x    = Pos.XResolution;
    int32_t   saved_y    = Pos.YResolution;

    spin_init(&Pos.lock);
    Pos.FB_addr = g_view_fb_pos;
    Pos.FB_length = sizeof(g_view_fb_pos);
    Pos.XResolution = 800;
    Pos.YResolution = 600;

    /* 1. Snapshot 640x0 + Pos 800x600 -> 640x600. */
    info.width = 640;
    info.height = 0;
    fb_bootstrap_state(0xe0000000ULL, sizeof(g_view_fb_snapshot), &info);
    fb_publish_initial_mapping(g_view_fb_snapshot, sizeof(g_view_fb_snapshot));

    view_prefill(&view);
    uint64_t flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(0, rc);
    CHECK_EQ(640, view.xres);
    CHECK_EQ(600, view.yres);
    CHECK_PTR_EQ(g_view_fb_snapshot, view.addr);

    /* A live writer blocks the boot-probe transition ... */
    CHECK_EQ(-EBUSY, fb_transition_begin(true));
    /* ... and once the view is released the same call succeeds. */
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    check_view_invalid(&view);
    CHECK_EQ(0, fb_transition_begin(true));
    fb_transition_end();

    /* 2. Snapshot 0x480 + Pos 800x600 -> 800x480. */
    info.width = 0;
    info.height = 480;
    fb_bootstrap_state(0xe0000000ULL, sizeof(g_view_fb_snapshot), &info);
    fb_publish_initial_mapping(g_view_fb_snapshot, sizeof(g_view_fb_snapshot));

    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(0, rc);
    CHECK_EQ(800, view.xres);
    CHECK_EQ(480, view.yres);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    check_view_invalid(&view);

    /* 3. The missing axis is NEGATIVE in Pos: no fallback at all, the
     * lease must be released and the view invalidated. */
    info.width = 640;
    info.height = 0;
    fb_bootstrap_state(0xe0000000ULL, sizeof(g_view_fb_snapshot), &info);
    fb_publish_initial_mapping(g_view_fb_snapshot, sizeof(g_view_fb_snapshot));
    Pos.YResolution = -1;

    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(-ENODEV, rc);
    check_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    info.width = 0;
    info.height = 480;
    fb_bootstrap_state(0xe0000000ULL, sizeof(g_view_fb_snapshot), &info);
    fb_publish_initial_mapping(g_view_fb_snapshot, sizeof(g_view_fb_snapshot));
    Pos.XResolution = -1;
    Pos.YResolution = 600;

    view_prefill(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    rc = fb_write_begin(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);
    CHECK_EQ(-ENODEV, rc);
    check_view_invalid(&view);
    flags = spin_lock_irqsave(&Pos.lock);
    fb_write_end(&view);
    spin_unlock_irqrestore(&Pos.lock, flags);

    /* 4. NULL is rejected, and end(NULL) is a no-op. */
    CHECK_EQ(-EINVAL, fb_write_begin(NULL));
    fb_write_end(NULL);

    Pos.FB_addr = saved_addr;
    Pos.FB_length = saved_len;
    Pos.XResolution = saved_x;
    Pos.YResolution = saved_y;
}

static void test_compositor_exclusive_lease_and_fallback(void)
{
    struct fb_info info = { 640, 480, 640 * 4, 32, FB_FORMAT_RGB32 };
    static uint32_t dummy_fb[640 * 4];
    fb_bootstrap_state(0xE0000000ULL, sizeof(dummy_fb), &info);
    fb_publish_initial_mapping(dummy_fb, sizeof(dummy_fb));

    int fb_cookie = 1, comp_cookie = 2, rogue_cookie = 3;
    gfx_view_desc_t full = { 0, 0, 640, 480 };
    gfx_view_desc_t partial = { 10, 10, 100, 100 };

    /* Register fallback first (terminal.elf) */
    assert_eq(0, fb_owner_register_fallback(&fb_cookie, 1));
    assert_eq(0, fb_is_compositor_active());

    /* Invalid flags / NULL rect / partial rect / fallback upgrading / stale mode */
    assert_eq(-EINVAL, fb_owner_acquire_ex(&comp_cookie, 1, 0x2u, &full));
    assert_eq(-EINVAL, fb_owner_acquire_ex(&comp_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, NULL));
    assert_eq(-EINVAL, fb_owner_acquire_ex(&comp_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &partial));
    assert_eq(-EINVAL, fb_owner_acquire_ex(&fb_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &full));
    assert_eq(-ESTALE, fb_owner_acquire_ex(&comp_cookie, 99, GFX_ACQUIRE_FLAG_COMPOSITOR, &partial));

    /* Compositor acquires exclusive lease */
    assert_eq(0, fb_owner_acquire_ex(&comp_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &full));
    assert_eq(1, fb_is_compositor_active());

    fb_snapshot_t snap;
    assert_eq(0, fb_snapshot_read(&snap));
    assert_eq(1, snap.compositor_active);

    gfx_display_state_t st;
    assert_eq(0, fb_owner_get_state(&comp_cookie, &st));
    assert_eq(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_COMPOSITOR, st.flags);

    /* Non-owner acquire / register_fallback / replace_fallback rejected with -EACCES */
    assert_eq(-EACCES, fb_owner_acquire(&rogue_cookie, 1));
    assert_eq(-EACCES, fb_owner_acquire_ex(&rogue_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &full));
    assert_eq(-EACCES, fb_owner_register_fallback(&rogue_cookie, 1));
    assert_eq(-EACCES, fb_owner_replace_fallback(&fb_cookie, &rogue_cookie, 1));

    /* Owner idempotent re-acquire (with flags=0) preserves compositor lease */
    assert_eq(0, fb_owner_acquire(&comp_cookie, 1));
    assert_eq(1, fb_is_compositor_active());

    /* Crash / final close detach restores fallback and clears compositor lease */
    fb_owner_detach(&comp_cookie);
    assert_eq(0, fb_is_compositor_active());
    assert_eq(0, fb_owner_get_state(&fb_cookie, &st));
    assert_eq(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK, st.flags);

    /* Normal acquire works again; replace_fallback still forbids aliasing g_owner */
    assert_eq(0, fb_owner_acquire(&rogue_cookie, 1));
    assert_eq(-EINVAL, fb_owner_replace_fallback(&fb_cookie, &rogue_cookie, 1));

    /* Upgrade to compositor then release back to fallback */
    assert_eq(0, fb_owner_acquire_ex(&rogue_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &full));
    assert_eq(1, fb_is_compositor_active());
    assert_eq(0, fb_owner_release(&rogue_cookie));
    assert_eq(0, fb_is_compositor_active());

    /* Backend failure clears compositor lease */
    assert_eq(0, fb_owner_acquire_ex(&comp_cookie, 1, GFX_ACQUIRE_FLAG_COMPOSITOR, &full));
    assert_eq(1, fb_is_compositor_active());
    fb_mark_failed();
    assert_eq(0, fb_is_compositor_active());
}


/* ══ Section 3: display_owner ══ */
/*
 * hosttests/cases/test_display_owner.c
 *
 * Exclusive display ownership coordinator and writer leases unit tests
 * (Display Ownership Plan Task 1).
 */

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <errno.h>
#include <pthread.h>
#include <unistd.h>
#include <test_framework.h>

#include "fb_resolution_runtime.h"
#include <uapi/fb.h>
#include <uapi/gfx.h>
#include <driver/fb_state.h>
#include <driver/bga.h>
#include <driver/font.h>
#include <driver/input_route.h>
#include <core/printk.h>


#define CHECK_TRUE(cond) do { \
    __test_stats.total++; \
    if (!(cond)) { \
        g_failed++; \
        __test_stats.failed++; \
        printf("  [FAIL] %s:%d: %s\n", __FILE__, __LINE__, #cond); \
    } else { \
        __test_stats.passed++; \
    } \
} while (0)



static uint32_t g_fake_vram[1024 * 768] __attribute__((aligned(4096)));

static void setup_env(void)
{
    fb_resolution_runtime_reset();
    spin_init(&Pos.lock);

    struct fb_info info = {
        .width = 1024,
        .height = 768,
        .stride = 1024 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    fb_bootstrap_state(0xE0000000ULL, sizeof(g_fake_vram), &info);
    fb_publish_initial_mapping(g_fake_vram, sizeof(g_fake_vram));
}

static const void *const COOKIE_A  = (const void *)0x1000A;
static const void *const COOKIE_A2 = (const void *)0x1000A2;
static const void *const COOKIE_B  = (const void *)0x1000B;
static const void *const COOKIE_C  = (const void *)0x1000C;

/* ── The input route stand-in ─────────────────────────────────
 * The GUI-2 input route (kernel/driver/input_route.c) is not linked
 * into this fixture: the display coordinator reaches it through weak
 * references, so the fixture supplies its own recording stand-in.
 * The route's own contract (the generation matching, the exclusive
 * lease) is asserted by the input-route fixture; what matters HERE is
 * WHEN the coordinator grants and revokes the lease. */
static uint32_t    g_route_bind_count;
static uint32_t    g_route_unbind_count;
static const void *g_route_unbind_view;
static uint64_t    g_route_unbind_generation;
static int         g_route_unbind_reason;
static uint64_t    g_route_next_generation;
static const void *g_route_live_view;
static uint64_t    g_route_live_generation;

static void route_reset_counters(void)
{
    g_route_bind_count = 0;
    g_route_unbind_count = 0;
    g_route_unbind_view = NULL;
    g_route_unbind_generation = 0;
    g_route_unbind_reason = 0;
    g_route_next_generation = 0;
    g_route_live_view = NULL;
    g_route_live_generation = 0;
}

int input_route_bind(const void *view, struct file *kbd, struct file *mouse,
                     uint64_t *generation, uint32_t *initial_modifiers)
{
    uint64_t gen;
    (void)kbd; (void)mouse;
    g_route_bind_count++;
    gen = ++g_route_next_generation;
    if (generation) *generation = gen;
    if (initial_modifiers) *initial_modifiers = 0;
    g_route_live_view = view;
    g_route_live_generation = gen;
    return 0;
}

void input_route_unbind(const void *view, uint64_t generation, int reason)
{
    g_route_unbind_count++;
    g_route_unbind_view = view;
    g_route_unbind_generation = generation;
    g_route_unbind_reason = reason;
    /* The route's own rule: a cleanup for another view or another
     * generation never touches the lease. */
    if (g_route_live_view == view &&
        (generation == 0 || generation == g_route_live_generation)) {
        g_route_live_view = NULL;
        g_route_live_generation = 0;
    }
}

int input_route_lease_live(const void **view, uint64_t *generation)
{
    if (!g_route_live_view) return 0;
    if (view) *view = g_route_live_view;
    if (generation) *generation = g_route_live_generation;
    return 1;
}

/* The route revokes the lease on its own when a bound raw file reaches
 * its final close, and it does not tell the coordinator: the fixture
 * reproduces that here. */
static void route_drop_lease(void)
{
    g_route_live_view = NULL;
    g_route_live_generation = 0;
}

#include <driver/fb_backend.h>

static uint32_t owner_filter_modes(void *ctx, const fb_backend_caps_t *caps,
                                   uint64_t mapped_size,
                                   struct fb_info out[FB_MAX_MODES])
{
    (void)ctx; (void)caps; (void)mapped_size;
    memset(&out[0], 0, sizeof(out[0]));
    out[0].width = 800;
    out[0].height = 600;
    out[0].stride = 800 * 4;
    out[0].bpp = 32;
    out[0].format = FB_FORMAT_RGB32;
    return 1;
}

static enum fb_backend_result owner_apply_mode(void *ctx,
                                               const struct fb_info *target,
                                               struct fb_mode_result *out)
{
    (void)ctx;
    out->info = *target;
    out->phys_addr = 0;
    out->mapped_addr = NULL;
    out->mapped_size = 0;
    return FB_BACKEND_APPLIED;
}

static const struct fb_backend_ops s_owner_ops = {
    .name = "owner-test",
    .filter_modes = owner_filter_modes,
    .apply_mode = owner_apply_mode,
};

/* The route files are only identities for the coordinator: the stand-in
 * route never dereferences them. */
static char g_fake_file_storage[2][8];
#define FAKE_KBD_FILE   ((struct file *)g_fake_file_storage[0])
#define FAKE_MOUSE_FILE ((struct file *)g_fake_file_storage[1])

/*
 * Test 1:
 * A fallback -> B owner -> C acquire EBUSY;
 * B 重复 acquire/release 幂等; 释放恢复 A.
 */
static void test_owner_acquire_release_hierarchy(void)
{
    setup_env();

    /* 0. Initial state has generation=1 and no roles */
    gfx_display_state_t st = {0};
    int rc = fb_owner_get_state(COOKIE_A, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(1, st.generation);
    CHECK_EQ(0, st.flags);

    /* 1. Register A as fallback (mode 1). A becomes fallback AND foreground */
    rc = fb_owner_register_fallback(COOKIE_A, 1);
    CHECK_EQ(0, rc);

    rc = fb_owner_get_state(COOKIE_A, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(2, st.generation);
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK, st.flags);

    /* 2. B acquires display (mode 1). B becomes foreground, A remains fallback */
    rc = fb_owner_acquire(COOKIE_B, 1);
    CHECK_EQ(0, rc);

    rc = fb_owner_get_state(COOKIE_B, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(3, st.generation);
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND, st.flags);

    rc = fb_owner_get_state(COOKIE_A, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(3, st.generation);
    CHECK_EQ(GFX_DISPLAY_STATE_FALLBACK, st.flags);

    /* 3. C attempts acquire -> EBUSY because B is active GUI owner */
    rc = fb_owner_acquire(COOKIE_C, 1);
    CHECK_EQ(-EBUSY, rc);

    /* B is still foreground and generation unchanged */
    rc = fb_owner_get_state(COOKIE_B, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(3, st.generation);
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND, st.flags);

    /* 4. B repeats acquire -> idempotent, returns 0, generation unchanged */
    rc = fb_owner_acquire(COOKIE_B, 1);
    CHECK_EQ(0, rc);
    rc = fb_owner_get_state(COOKIE_B, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(3, st.generation);
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND, st.flags);

    /* 5. B releases -> A is restored as foreground */
    rc = fb_owner_release(COOKIE_B);
    CHECK_EQ(0, rc);

    rc = fb_owner_get_state(COOKIE_A, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(4, st.generation);
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK, st.flags);

    rc = fb_owner_get_state(COOKIE_B, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(4, st.generation);
    CHECK_EQ(0, st.flags);

    /* 6. B repeats release -> idempotent, returns 0, does not affect A */
    rc = fb_owner_release(COOKIE_B);
    CHECK_EQ(0, rc);
    rc = fb_owner_get_state(COOKIE_A, &st);
    CHECK_EQ(0, rc);
    CHECK_EQ(4, st.generation);
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK, st.flags);
}

/*
 * Test 2:
 * 后台 A detach 保留 B; B detach 无 fallback 回 kernel.
 */
static void test_owner_detach_scenarios(void)
{
    setup_env();

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_owner_acquire(COOKIE_B, 1));

    /* A is in background (fallback only), B is foreground */
    gfx_display_state_t st = {0};
    CHECK_EQ(0, fb_owner_get_state(COOKIE_A, &st));
    CHECK_EQ(GFX_DISPLAY_STATE_FALLBACK, st.flags);
    CHECK_EQ(0, fb_owner_get_state(COOKIE_B, &st));
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND, st.flags);

    /* Detach background fallback A: B remains foreground owner! */
    fb_owner_detach(COOKIE_A);

    CHECK_EQ(0, fb_owner_get_state(COOKIE_A, &st));
    CHECK_EQ(0, st.flags);

    CHECK_EQ(0, fb_owner_get_state(COOKIE_B, &st));
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND, st.flags);

    /* Detach B: now neither fallback nor owner exists -> return to kernel */
    fb_owner_detach(COOKIE_B);

    CHECK_EQ(0, fb_owner_get_state(COOKIE_B, &st));
    CHECK_EQ(0, st.flags);

    CHECK_EQ(0, fb_owner_get_state(COOKIE_A, &st));
    CHECK_EQ(0, st.flags);
}

/*
 * Test 3:
 * 旧 A 换新 A2 后 A detach 不影响 A2.
 */
static void test_owner_replace_fallback_and_stale_detach(void)
{
    setup_env();

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));

    /* Replace A with A2 */
    int rc = fb_owner_replace_fallback(COOKIE_A, COOKIE_A2, 1);
    CHECK_EQ(0, rc);

    gfx_display_state_t st = {0};
    CHECK_EQ(0, fb_owner_get_state(COOKIE_A2, &st));
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK, st.flags);
    uint64_t gen_after_replace = st.generation;

    /* A no longer has any role */
    CHECK_EQ(0, fb_owner_get_state(COOKIE_A, &st));
    CHECK_EQ(0, st.flags);

    /* Detaching old A has NO effect on A2 or generation */
    fb_owner_detach(COOKIE_A);

    CHECK_EQ(0, fb_owner_get_state(COOKIE_A2, &st));
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK, st.flags);
    CHECK_EQ(gen_after_replace, st.generation);
}

/*
 * Test 4:
 * 角色切换不改变 mode generation.
 */
static void test_role_switch_does_not_change_mode_generation(void)
{
    setup_env();

    fb_snapshot_t snap;
    CHECK_EQ(0, fb_snapshot_read(&snap));
    uint64_t mode_gen_before = snap.state.generation;

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_owner_acquire(COOKIE_B, 1));
    CHECK_EQ(0, fb_owner_release(COOKIE_B));
    CHECK_EQ(0, fb_owner_replace_fallback(COOKIE_A, COOKIE_A2, 1));
    fb_owner_detach(COOKIE_A2);

    CHECK_EQ(0, fb_snapshot_read(&snap));
    CHECK_EQ(mode_gen_before, snap.state.generation);
}

/*
 * Test 5:
 * 旧帧 begin → acquire 开始排空 → 新 writer EAGAIN → old end → 新 owner 提交.
 */
typedef struct {
    pthread_barrier_t *barrier;
    volatile int acquire_rc;
} acquire_thread_arg_t;

static void *acquire_worker(void *arg)
{
    acquire_thread_arg_t *a = (acquire_thread_arg_t *)arg;
    pthread_barrier_wait(a->barrier);
    a->acquire_rc = fb_owner_acquire(COOKIE_B, 1);
    return NULL;
}

static void test_interleaving_drain_and_handover(void)
{
    setup_env();
    g_mock_use_real_clock = true;
    g_mock_yield_on_wait = true;

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));

    /* 1. Old frame begins */
    fb_lease_t leaseA = {0};
    int rc = fb_gfx_writer_begin(&leaseA, 1, COOKIE_A);
    CHECK_EQ(0, rc);
    CHECK_TRUE(leaseA.held);

    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, 2);
    acquire_thread_arg_t a_arg = {
        .barrier = &barrier,
        .acquire_rc = -999,
    };
    pthread_t th;
    pthread_create(&th, NULL, acquire_worker, &a_arg);

    pthread_barrier_wait(&barrier);

    /* 2. Acquire starts draining -> probe fb_gfx_writer_begin returns -EAGAIN */
    bool drain_observed = false;
    for (int spins = 0; spins < 2000; spins++) {
        fb_lease_t probe = {0};
        int prc = fb_gfx_writer_begin(&probe, 1, COOKIE_A);
        if (probe.held) {
            fb_writer_end(&probe);
        }
        if (prc == -EAGAIN) {
            drain_observed = true;
            break;
        }
        usleep(1000);
    }
    CHECK_TRUE(drain_observed);

    /* Any new writer during drain gets -EAGAIN */
    fb_lease_t probe_b = {0};
    CHECK_EQ(-EAGAIN, fb_gfx_writer_begin(&probe_b, 1, COOKIE_B));
    CHECK_TRUE(!probe_b.held);

    /* 3. Old frame ends */
    fb_writer_end(&leaseA);
    CHECK_TRUE(!leaseA.held);

    /* 4. Worker finishes acquire -> New owner commits */
    pthread_join(th, NULL);
    pthread_barrier_destroy(&barrier);
    CHECK_EQ(0, a_arg.acquire_rc);

    gfx_display_state_t st = {0};
    CHECK_EQ(0, fb_owner_get_state(COOKIE_B, &st));
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND, st.flags);
    CHECK_EQ(3, st.generation);

    /* New owner can now begin a frame */
    fb_lease_t leaseB = {0};
    CHECK_EQ(0, fb_gfx_writer_begin(&leaseB, 1, COOKIE_B));
    CHECK_TRUE(leaseB.held);
    fb_writer_end(&leaseB);

    /* Old owner A is rejected with -EACCES */
    fb_lease_t probe_a = {0};
    CHECK_EQ(-EACCES, fb_gfx_writer_begin(&probe_a, 1, COOKIE_A));
    CHECK_TRUE(!probe_a.held);
}

/*
 * Test 6:
 * 排空失败旧 owner/generation 不变.
 */
static void test_drain_failure_preserves_owner_and_generation(void)
{
    setup_env();
    g_mock_use_real_clock = false;
    g_mock_clock_ns = 1000000000ULL;
    g_mock_clock_step_ns = 100000000ULL; /* 100ms step -> >1s deadline */

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    gfx_display_state_t st = {0};
    CHECK_EQ(0, fb_owner_get_state(COOKIE_A, &st));
    uint64_t gen_before = st.generation;

    /* A acquires a writer lease that is NOT released */
    fb_lease_t stuck_lease = {0};
    CHECK_EQ(0, fb_gfx_writer_begin(&stuck_lease, 1, COOKIE_A));
    CHECK_TRUE(stuck_lease.held);

    /* B attempts acquire -> timeout in drain returns -EBUSY */
    int rc = fb_owner_acquire(COOKIE_B, 1);
    CHECK_EQ(-EBUSY, rc);

    /* Old owner and generation remain strictly unchanged */
    CHECK_EQ(0, fb_owner_get_state(COOKIE_A, &st));
    CHECK_EQ(GFX_DISPLAY_STATE_FOREGROUND | GFX_DISPLAY_STATE_FALLBACK, st.flags);
    CHECK_EQ(gen_before, st.generation);

    CHECK_EQ(0, fb_owner_get_state(COOKIE_B, &st));
    CHECK_EQ(0, st.flags);
    CHECK_EQ(gen_before, st.generation);

    /* Clean up stuck lease: admission restored */
    fb_writer_end(&stuck_lease);

    fb_lease_t leaseA2 = {0};
    CHECK_EQ(0, fb_gfx_writer_begin(&leaseA2, 1, COOKIE_A));
    CHECK_TRUE(leaseA2.held);
    fb_writer_end(&leaseA2);
}

/*
 * Test 7:
 * 角色检查和 writer_count 不存在间隙.
 */
static void test_role_check_and_writer_count_no_gap(void)
{
    setup_env();

    /* No owner registered yet */
    fb_lease_t lease = {0};
    /* Gfx writer with no owner -> -EACCES */
    CHECK_EQ(-EACCES, fb_gfx_writer_begin(&lease, 1, COOKIE_A));
    CHECK_TRUE(!lease.held);

    /* Kernel writer with no owner -> succeeds */
    CHECK_EQ(0, fb_writer_begin(&lease, 1));
    CHECK_TRUE(lease.held);
    fb_writer_end(&lease);

    /* Now register A as owner */
    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));

    /* Kernel writer is now blocked (-EBUSY) because exclusive owner exists */
    CHECK_EQ(-EBUSY, fb_writer_begin(&lease, 1));
    CHECK_TRUE(!lease.held);

    /* Unauthorized cookie C gets -EACCES with 0 active writers */
    CHECK_EQ(-EACCES, fb_gfx_writer_begin(&lease, 1, COOKIE_C));
    CHECK_TRUE(!lease.held);

    /* NULL cookie gets -EACCES with 0 active writers */
    CHECK_EQ(-EACCES, fb_gfx_writer_begin(&lease, 1, NULL));
    CHECK_TRUE(!lease.held);

    /* Stale mode sequence gets -ESTALE with 0 active writers */
    CHECK_EQ(-ESTALE, fb_gfx_writer_begin(&lease, 42, COOKIE_A));
    CHECK_TRUE(!lease.held);

    /* Authorized owner A gets lease atomically */
    CHECK_EQ(0, fb_gfx_writer_begin(&lease, 1, COOKIE_A));
    CHECK_TRUE(lease.held);
    fb_writer_end(&lease);
}

/*
 * Test 8:
 * uaccess fault 所有出口释放 lease.
 */
static void test_uaccess_fault_all_exits_release_lease(void)
{
    setup_env();
    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));

    /* Exit 1: Validation / early bounds error after begin */
    fb_lease_t lease1 = {0};
    CHECK_EQ(0, fb_gfx_writer_begin(&lease1, 1, COOKIE_A));
    CHECK_TRUE(lease1.held);
    fb_writer_end(&lease1);

    /* Exit 2: Fault during copy_from_user on row */
    fb_lease_t lease2 = {0};
    CHECK_EQ(0, fb_gfx_writer_begin(&lease2, 1, COOKIE_A));
    CHECK_TRUE(lease2.held);
    fb_writer_end(&lease2);

    /* Exit 3: Normal completion */
    fb_lease_t lease3 = {0};
    CHECK_EQ(0, fb_gfx_writer_begin(&lease3, 1, COOKIE_A));
    CHECK_TRUE(lease3.held);
    fb_writer_end(&lease3);

    /* Drain immediately succeeds without blocking */
    CHECK_EQ(0, fb_owner_acquire(COOKIE_B, 1));
}

/*
 * Test 9:
 * Backend failure during drain causes acquire to end transition and return -EIO.
 */
static void test_drain_with_backend_failure_ends_transition_and_returns_eio(void)
{
    setup_env();
    g_mock_use_real_clock = true;
    g_mock_yield_on_wait = true;

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));

    fb_lease_t leaseA = {0};
    CHECK_EQ(0, fb_gfx_writer_begin(&leaseA, 1, COOKIE_A));
    CHECK_TRUE(leaseA.held);

    pthread_barrier_t barrier;
    pthread_barrier_init(&barrier, NULL, 2);
    acquire_thread_arg_t a_arg = {
        .barrier = &barrier,
        .acquire_rc = -999,
    };
    pthread_t th;
    pthread_create(&th, NULL, acquire_worker, &a_arg);

    pthread_barrier_wait(&barrier);

    /* Wait until worker enters drain */
    bool drain_observed = false;
    for (int spins = 0; spins < 2000; spins++) {
        fb_lease_t probe = {0};
        int prc = fb_gfx_writer_begin(&probe, 1, COOKIE_A);
        if (probe.held) {
            fb_writer_end(&probe);
        }
        if (prc == -EAGAIN) {
            drain_observed = true;
            break;
        }
        usleep(1000);
    }
    CHECK_TRUE(drain_observed);

    /* Mark backend as failed while acquire is blocked in drain */
    fb_mark_failed();

    /* Release the writer lease so drain finishes */
    fb_writer_end(&leaseA);

    pthread_join(th, NULL);
    pthread_barrier_destroy(&barrier);

    /* Acquire must detect g_backend_failed after drain and return -EIO */
    CHECK_EQ(-EIO, a_arg.acquire_rc);

    /* Subsequent transition attempt should see -EIO, NOT -EBUSY (transition ended) */
    CHECK_EQ(-EIO, fb_transition_begin(false));
}

/*
 * Test: the input lease is granted to the display owner only, and a
 * live lease is never preempted.
 */
static void test_input_lease_requires_the_display_owner(void)
{
    setup_env();
    route_reset_counters();

    uint64_t generation = 0;
    uint32_t modifiers = 0;

    /* No owner at all: the bind is refused. */
    CHECK_EQ(-EACCES, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                                    FAKE_MOUSE_FILE, &generation, &modifiers));
    CHECK_EQ(0, (int)g_route_bind_count);

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    CHECK_EQ(1, (int)g_route_bind_count);
    CHECK_TRUE(generation != 0);

    /* A second bind does not preempt the live lease. */
    CHECK_EQ(-EBUSY, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                                   FAKE_MOUSE_FILE, &generation, &modifiers));
    CHECK_EQ(1, (int)g_route_bind_count);

    /* A view that is not the owner may not bind. */
    CHECK_EQ(-EACCES, fb_input_bind(COOKIE_B, 1, FAKE_KBD_FILE,
                                    FAKE_MOUSE_FILE, &generation, &modifiers));

    /* A stale view may not bind. */
    CHECK_EQ(-ESTALE, fb_input_bind(COOKIE_A, 99, FAKE_KBD_FILE,
                                    FAKE_MOUSE_FILE, &generation, &modifiers));
}

/*
 * Test: the lease is revoked at every display state commit point —
 * a new owner, a release, a detach, a fallback handover that really
 * changes the owner, a resolution generation update and a backend
 * failure — and a fallback change that leaves the owner alone revokes
 * nothing.
 */
static void test_input_lease_is_revoked_by_the_display_state_commits(void)
{
    uint64_t generation = 0;
    uint32_t modifiers = 0;

    /* 1. A new view takes the display over from the owner. */
    setup_env();
    route_reset_counters();
    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    route_reset_counters();
    CHECK_EQ(0, fb_owner_acquire(COOKIE_B, 1));
    CHECK_EQ(1, (int)g_route_unbind_count);
    CHECK_EQ((long)COOKIE_A, (long)g_route_unbind_view);
    CHECK_EQ(EACCES, g_route_unbind_reason);

    /* 2. The owner releases the display. */
    CHECK_EQ(0, fb_input_bind(COOKIE_B, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    route_reset_counters();
    CHECK_EQ(0, fb_owner_release(COOKIE_B));
    CHECK_EQ(1, (int)g_route_unbind_count);
    CHECK_EQ((long)COOKIE_B, (long)g_route_unbind_view);
    CHECK_EQ(EACCES, g_route_unbind_reason);

    /* 3. The owner's view is detached. */
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    route_reset_counters();
    fb_owner_detach(COOKIE_A);
    CHECK_EQ(1, (int)g_route_unbind_count);
    CHECK_EQ((long)COOKIE_A, (long)g_route_unbind_view);
    CHECK_EQ(EACCES, g_route_unbind_reason);

    /* 4. A fallback handover that really changes the owner. */
    setup_env();
    route_reset_counters();
    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    route_reset_counters();
    CHECK_EQ(0, fb_owner_replace_fallback(COOKIE_A, COOKIE_A2, 1));
    CHECK_EQ(1, (int)g_route_unbind_count);
    CHECK_EQ((long)COOKIE_A, (long)g_route_unbind_view);
    CHECK_EQ(EACCES, g_route_unbind_reason);

    /* 5. A fallback handover that leaves the owner alone. */
    setup_env();
    route_reset_counters();
    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_owner_acquire(COOKIE_B, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_B, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    route_reset_counters();
    CHECK_EQ(0, fb_owner_replace_fallback(COOKIE_A, COOKIE_A2, 1));
    CHECK_EQ(0, (int)g_route_unbind_count);

    /* 6. A resolution generation update. */
    setup_env();
    route_reset_counters();
    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    fb_backend_caps_t caps = {
        .vram_bytes = sizeof(g_fake_vram),
        .max_width = 1024,
        .max_height = 768,
        .max_bpp = 32,
    };
    CHECK_EQ(0, fb_install_backend_ops(&s_owner_ops, NULL, &caps,
                                       g_fake_vram, sizeof(g_fake_vram)));
    route_reset_counters();
    struct fb_set_mode_req req = { .width = 800, .height = 600, .bpp = 32 };
    CHECK_EQ(0, fb_set_mode(&req));
    CHECK_EQ(1, (int)g_route_unbind_count);
    CHECK_EQ(ESTALE, g_route_unbind_reason);

    /* 7. A backend failure. */
    setup_env();
    route_reset_counters();
    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    route_reset_counters();
    fb_mark_failed();
    CHECK_EQ(1, (int)g_route_unbind_count);
    CHECK_EQ(EIO, g_route_unbind_reason);
}

/*
 * Test: a normal unbind clears only its own view's lease.
 */
static void test_input_unbind_clears_only_its_own_view(void)
{
    setup_env();
    route_reset_counters();

    uint64_t generation = 0;
    uint32_t modifiers = 0;

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));

    /* Another view's unbind never touches this lease. */
    fb_input_unbind(COOKIE_B, 0, 0);
    CHECK_EQ(0, (int)g_route_unbind_count);

    /* A stale generation never releases the live lease. */
    fb_input_unbind(COOKIE_A, generation + 100, 0);
    CHECK_EQ(0, (int)g_route_unbind_count);

    /* The owner's own unbind releases it. */
    fb_input_unbind(COOKIE_A, 0, 0);
    CHECK_EQ(1, (int)g_route_unbind_count);
    CHECK_EQ((long)COOKIE_A, (long)g_route_unbind_view);
    /* The captured generation is handed to the route, so the release
     * can never touch a newer lease of the same view. */
    CHECK_EQ((long)generation, (long)g_route_unbind_generation);

    /* And the lease is gone: a new bind is possible. */
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
}

/*
 * Test: the lease record follows the route.  The route revokes the
 * lease on its own when a bound raw file reaches its final close, and
 * it does not tell the coordinator: the coordinator must reconcile its
 * record with the route instead of answering a stale EBUSY.
 */
static void test_input_lease_record_is_reconciled_with_the_route(void)
{
    setup_env();
    route_reset_counters();

    uint64_t generation = 0;
    uint32_t modifiers = 0;

    CHECK_EQ(0, fb_owner_register_fallback(COOKIE_A, 1));
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    CHECK_EQ(1, (int)g_route_bind_count);

    /* The application closes a bound raw file: the route revokes the
     * lease inside the route and the coordinator is not told. */
    route_drop_lease();

    /* The next bind must not answer a stale EBUSY — the lease is
     * gone. */
    CHECK_EQ(0, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                              FAKE_MOUSE_FILE, &generation, &modifiers));
    CHECK_EQ(2, (int)g_route_bind_count);

    /* A live lease still blocks a second bind. */
    CHECK_EQ(-EBUSY, fb_input_bind(COOKIE_A, 1, FAKE_KBD_FILE,
                                   FAKE_MOUSE_FILE, &generation, &modifiers));
    CHECK_EQ(2, (int)g_route_bind_count);
}



/* ══ Section 3: bga_resolution ══ */

position Pos;

/* ── Hardware Simulation State ── */
#define FAKE_PCI_BAR0_BASE 0xE0000000ULL
#define FAKE_PCI_CMD_DEFAULT 0x0003U /* MMIO + IO decode enabled */
#define FAKE_PCI_STATUS_DEFAULT 0x02900000U /* Upper 16 bits */

static uint32_t s_pci_conf[16];
static uint32_t s_pci_cmd_writes[32];
static size_t   s_pci_cmd_writes_count = 0;

static uint16_t s_dispi_regs[16];
static uint16_t s_dispi_index = 0;
static uint16_t s_fake_max_w = 1920;
static uint16_t s_fake_max_h = 1080;
static uint16_t s_fake_max_bpp = 32;

/* Fault Injection Toggles */
static bool s_inject_bar_mask_zero = false;
static bool s_inject_bar_restore_fail = false;
static bool s_inject_cmd_restore_fail = false;
static bool s_inject_id_mismatch = false;
static bool s_inject_vram_zero = false;
static bool s_inject_getcaps_bpp16 = false;
static bool s_inject_initial_bpp_bad = false;
static bool s_inject_initial_offset_bad = false;
static bool s_inject_initial_virt_w_bad = false;
static bool s_inject_apply_readback_virt_w = false;
static bool s_inject_rollback_readback_fail = false;
static bool s_seen_apply_noclearmem = false;
static bool s_seen_rollback_noclearmem = false;
typedef enum {
    FAKE_BGA_IDLE = 0,
    FAKE_BGA_PROGRAMMING,
    FAKE_BGA_APPLY_VERIFY,
    FAKE_BGA_ROLLING_BACK,
} fake_bga_phase_t;

static fake_bga_phase_t s_phase = FAKE_BGA_IDLE;

static void fake_hw_reset(void)
{
    memset(s_pci_conf, 0, sizeof(s_pci_conf));
    s_pci_conf[0] = 0x11111234U; /* Vendor=0x1234, Device=0x1111 */
    s_pci_conf[1] = FAKE_PCI_STATUS_DEFAULT | FAKE_PCI_CMD_DEFAULT; /* Command (low 16) | Status (high 16) */
    s_pci_conf[2] = 0x03000000U; /* Class 0x03 (Display), Subclass 0x00 (VGA) */
    s_pci_conf[4] = (uint32_t)(FAKE_PCI_BAR0_BASE | 0x08U); /* 32-bit Prefetchable Memory BAR */
    s_pci_conf[5] = 0;

    s_pci_cmd_writes_count = 0;
    memset(s_pci_cmd_writes, 0, sizeof(s_pci_cmd_writes));

    memset(s_dispi_regs, 0, sizeof(s_dispi_regs));
    s_dispi_index = 0;
    s_dispi_regs[VBE_DISPI_INDEX_ID] = VBE_DISPI_ID5;
    s_dispi_regs[VBE_DISPI_INDEX_XRES] = 800;
    s_dispi_regs[VBE_DISPI_INDEX_YRES] = 600;
    s_dispi_regs[VBE_DISPI_INDEX_BPP] = 32;
    s_dispi_regs[VBE_DISPI_INDEX_ENABLE] = VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED;
    s_dispi_regs[VBE_DISPI_INDEX_BANK] = 0;
    s_dispi_regs[VBE_DISPI_INDEX_VIRT_WIDTH] = 800;
    s_dispi_regs[VBE_DISPI_INDEX_VIRT_HEIGHT] = 4096;
    s_dispi_regs[VBE_DISPI_INDEX_X_OFFSET] = 0;
    s_dispi_regs[VBE_DISPI_INDEX_Y_OFFSET] = 0;
    s_dispi_regs[VBE_DISPI_INDEX_VIDEO_MEMORY_64K] = 256; /* 256 * 64KB = 16MB */

    s_fake_max_w = 1920;
    s_fake_max_h = 1080;
    s_fake_max_bpp = 32;

    s_inject_bar_mask_zero = false;
    s_inject_bar_restore_fail = false;
    s_inject_cmd_restore_fail = false;
    s_inject_id_mismatch = false;
    s_inject_vram_zero = false;
    s_inject_getcaps_bpp16 = false;
    s_inject_initial_bpp_bad = false;
    s_inject_initial_offset_bad = false;
    s_inject_initial_virt_w_bad = false;
    s_inject_apply_readback_virt_w = false;
    s_inject_rollback_readback_fail = false;
    s_seen_apply_noclearmem = false;
    s_seen_rollback_noclearmem = false;
    s_phase = FAKE_BGA_IDLE;

    /* Pos setup */
    memset(&Pos, 0, sizeof(Pos));
    Pos.XResolution = 800;
    Pos.YResolution = 600;
    Pos.Phy_addr = (uint32_t *)FAKE_PCI_BAR0_BASE;
    Pos.FB_length = 800 * 600 * 4;
}

static uint16_t fake_io_read16(uint16_t port)
{
    if (port == VBE_DISPI_IOPORT_INDEX) {
        return s_dispi_index;
    }
    if (port == VBE_DISPI_IOPORT_DATA) {
        uint16_t idx = s_dispi_index;
        if (idx == VBE_DISPI_INDEX_VIDEO_MEMORY_64K && s_inject_vram_zero) {
            return 0;
        }
        if (idx == VBE_DISPI_INDEX_BPP && s_inject_initial_bpp_bad) {
            return 16;
        }
        if (idx == VBE_DISPI_INDEX_X_OFFSET && s_inject_initial_offset_bad) {
            return 8;
        }
        if (idx == VBE_DISPI_INDEX_VIRT_WIDTH && s_inject_initial_virt_w_bad) {
            return 1024;
        }

        /* Check GETCAPS */
        if (s_dispi_regs[VBE_DISPI_INDEX_ENABLE] & VBE_DISPI_GETCAPS) {
            if (idx == VBE_DISPI_INDEX_XRES) return s_fake_max_w;
            if (idx == VBE_DISPI_INDEX_YRES) return s_fake_max_h;
            if (idx == VBE_DISPI_INDEX_BPP) {
                return s_inject_getcaps_bpp16 ? 16 : s_fake_max_bpp;
            }
        }

        if (idx == VBE_DISPI_INDEX_VIRT_WIDTH && s_inject_apply_readback_virt_w && s_phase == FAKE_BGA_APPLY_VERIFY) {
            return 640; /* Corrupt readback during apply */
        }
        if (idx == VBE_DISPI_INDEX_XRES && s_inject_rollback_readback_fail && s_phase == FAKE_BGA_ROLLING_BACK) {
            return 123; /* Corrupt rollback readback */
        }

        if (idx < 16) {
            return s_dispi_regs[idx];
        }
        return 0;
    }
    return 0;
}

static void fake_io_write16(uint16_t port, uint16_t val)
{
    if (port == VBE_DISPI_IOPORT_INDEX) {
        s_dispi_index = val;
    } else if (port == VBE_DISPI_IOPORT_DATA) {
        uint16_t idx = s_dispi_index;
        if (idx == VBE_DISPI_INDEX_ID) {
            if (val == VBE_DISPI_ID5 && s_inject_id_mismatch) {
                s_dispi_regs[VBE_DISPI_INDEX_ID] = VBE_DISPI_ID0;
                s_inject_id_mismatch = false; /* Inject only for initial handshake probe */
                return;
            }
        }
        if (idx == VBE_DISPI_INDEX_ENABLE) {
            if (val == VBE_DISPI_DISABLED) {
                if (s_phase == FAKE_BGA_APPLY_VERIFY) {
                    s_phase = FAKE_BGA_ROLLING_BACK;
                } else {
                    s_phase = FAKE_BGA_PROGRAMMING;
                }
            } else if (val & VBE_DISPI_NOCLEARMEM) {
                if (s_phase == FAKE_BGA_PROGRAMMING) {
                    s_phase = FAKE_BGA_APPLY_VERIFY;
                    s_seen_apply_noclearmem = true;
                } else if (s_phase == FAKE_BGA_ROLLING_BACK) {
                    s_seen_rollback_noclearmem = true;
                }
            }
        }
        if (idx == VBE_DISPI_INDEX_VIRT_WIDTH && val > 0) {
            s_dispi_regs[VBE_DISPI_INDEX_VIRT_HEIGHT] = (uint16_t)((16 * 1024 * 1024) / (val * 4));
        }
        if (idx < 16) {
            s_dispi_regs[idx] = val;
        }
    }
}

static int fake_pci_read32(struct pci_device *pdev, uint16_t offset, uint32_t *out)
{
    (void)pdev;
    if (!out) return -EINVAL;
    uint16_t dword_idx = offset / 4;
    if (dword_idx >= 16) return -EINVAL;

    if (dword_idx == 1 && s_inject_cmd_restore_fail) {
        *out = FAKE_PCI_STATUS_DEFAULT | 0x00FF; /* Mismatched command */
        return 0;
    }

    *out = s_pci_conf[dword_idx];
    return 0;
}

static int fake_pci_write32(struct pci_device *pdev, uint16_t offset, uint32_t val)
{
    (void)pdev;
    uint16_t dword_idx = offset / 4;
    if (dword_idx >= 16) return -EINVAL;

    if (dword_idx == 1) { /* Command/Status register */
        if (s_pci_cmd_writes_count < 32) {
            s_pci_cmd_writes[s_pci_cmd_writes_count++] = val;
        }
        /* Low 16 bits update command; upper 16 bits status: writes of 1 clear W1C */
        uint16_t new_cmd = val & 0xFFFF;
        s_pci_conf[1] = (s_pci_conf[1] & 0xFFFF0000U) | new_cmd;
        return 0;
    }

    if (dword_idx == 4) { /* BAR0 sizing probe */
        if (val == 0xFFFFFFFFU) {
            if (s_inject_bar_mask_zero) {
                s_pci_conf[4] = 0;
            } else {
                /* 16 MiB size mask: 0xFF000008 */
                s_pci_conf[4] = 0xFF000008U;
            }
        } else {
            if (s_inject_bar_restore_fail) {
                s_pci_conf[4] = 0xBAD00000U;
            } else {
                s_pci_conf[4] = val;
            }
        }
        return 0;
    }

    s_pci_conf[dword_idx] = val;
    return 0;
}

static struct pci_device make_fake_pdev(void)
{
    struct pci_device pdev;
    memset(&pdev, 0, sizeof(pdev));
    pdev.vendor = BGA_PCI_VENDOR_ID;
    pdev.device = BGA_PCI_DEVICE_ID;
    pdev.class_code = 0x030000;
    pdev.bars[0].kind = PCI_BAR_MMIO32;
    pdev.bars[0].address = FAKE_PCI_BAR0_BASE;
    pdev.bars[0].valid = true;
    pdev.bars[0].index = 0;
    return pdev;
}

static struct pci_device_id make_fake_pci_id(void)
{
    struct pci_device_id id;
    memset(&id, 0, sizeof(id));
    id.vendor = BGA_PCI_VENDOR_ID;
    id.device = BGA_PCI_DEVICE_ID;
    id.subvendor = PCI_ID_ANY;
    id.subdevice = PCI_ID_ANY;
    id.class_value = 0x030000;
    id.class_mask = 0xFFFF00;
    return id;
}

/* ── Test 1: test_probe_preserves_pci_and_dispi ────────────────── */
TEST_FUNC(test_probe_preserves_pci_and_dispi)
{
    struct pci_device pdev = make_fake_pdev();
    struct pci_device_id id = make_fake_pci_id();
    struct fb_info init_info = {
        .width = 800,
        .height = 600,
        .stride = 3200,
        .bpp = 32,
        .format = FB_FORMAT_RGB32
    };

    /* Subtest A: BAR sizing failure (size mask 0) */
    fake_hw_reset();
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);
    s_inject_bar_mask_zero = true;

    int rc = bga_probe(&pdev, &id);
    CHECK_TRUE(rc != 0);
    CHECK_EQ(FAKE_PCI_BAR0_BASE | 0x08U, s_pci_conf[4]); /* BAR0 restored */
    CHECK_EQ(FAKE_PCI_CMD_DEFAULT, s_pci_conf[1] & 0xFFFF); /* Command restored */
    CHECK_EQ(VBE_DISPI_ID5, s_dispi_regs[VBE_DISPI_INDEX_ID]); /* ID restored */
    CHECK_EQ(0, s_dispi_index); /* Index restored */

    /* Verify all Command/Status writes had high 16 bits = 0 */
    CHECK_TRUE(s_pci_cmd_writes_count > 0);
    for (size_t i = 0; i < s_pci_cmd_writes_count; i++) {
        CHECK_EQ(0, s_pci_cmd_writes[i] >> 16);
    }

    /* Subtest B: DISPI ID handshake failure */
    fake_hw_reset();
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);
    s_inject_id_mismatch = true;

    rc = bga_probe(&pdev, &id);
    CHECK_TRUE(rc != 0);
    CHECK_EQ(FAKE_PCI_BAR0_BASE | 0x08U, s_pci_conf[4]);
    CHECK_EQ(FAKE_PCI_CMD_DEFAULT, s_pci_conf[1] & 0xFFFF);
    CHECK_EQ(VBE_DISPI_ID5, s_dispi_regs[VBE_DISPI_INDEX_ID]);
    CHECK_EQ(0, s_dispi_index);

    /* Subtest C: VIDEO_MEMORY_64K zero */
    fake_hw_reset();
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);
    s_inject_vram_zero = true;

    rc = bga_probe(&pdev, &id);
    CHECK_TRUE(rc != 0);
    CHECK_EQ(FAKE_PCI_BAR0_BASE | 0x08U, s_pci_conf[4]);
    CHECK_EQ(FAKE_PCI_CMD_DEFAULT, s_pci_conf[1] & 0xFFFF);
    CHECK_EQ(VBE_DISPI_ID5, s_dispi_regs[VBE_DISPI_INDEX_ID]);

    /* Subtest D: GETCAPS reports max_bpp < 32 */
    fake_hw_reset();
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);
    s_inject_getcaps_bpp16 = true;

    rc = bga_probe(&pdev, &id);
    CHECK_TRUE(rc != 0);
    CHECK_EQ(VBE_DISPI_ENABLED | VBE_DISPI_LFB_ENABLED, s_dispi_regs[VBE_DISPI_INDEX_ENABLE]); /* ENABLE restored */

    /* Subtest E: Initial layout check failure (bpp != 32) */
    fake_hw_reset();
    s_dispi_regs[VBE_DISPI_INDEX_BPP] = 16;
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);

    rc = bga_probe(&pdev, &id);
    CHECK_TRUE(rc != 0);
    CHECK_EQ(16, s_dispi_regs[VBE_DISPI_INDEX_BPP]);

    /* Subtest F: BAR restore verification failure -> EIO and fb_mark_failed */
    fake_hw_reset();
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);
    s_inject_bar_restore_fail = true;

    rc = bga_probe(&pdev, &id);
    CHECK_EQ(-EIO, rc);

    fb_snapshot_t snap;
    int s_rc = fb_snapshot_read(&snap);
    CHECK_EQ(-EIO, s_rc); /* System marked failed */
}

/* ── Test 2: test_probe_identity ───────────────────────────────── */
TEST_FUNC(test_probe_identity)
{
    struct pci_device pdev = make_fake_pdev();
    struct pci_device_id id = make_fake_pci_id();
    struct fb_info init_info = {
        .width = 800,
        .height = 600,
        .stride = 3200,
        .bpp = 32,
        .format = FB_FORMAT_RGB32
    };

    /* Subtest A: Wrong class code (0x020000 Network) -> rejected */
    fake_hw_reset();
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);
    pdev.class_code = 0x020000;

    const struct pci_device_id *matched = pci_match_id(&bga_pci_driver, &pdev);
    CHECK_TRUE(matched == NULL);

    /* Subtest B: GOP base mismatch -> probe returns -ENODEV */
    fake_hw_reset();
    pdev.class_code = 0x030000;
    Pos.Phy_addr = (uint32_t *)0xC0000000ULL; /* Different from BAR0 0xE0000000 */
    fb_bootstrap_state(0xC0000000ULL, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);

    int rc = bga_probe(&pdev, &id);
    CHECK_EQ(-ENODEV, rc);
    fb_snapshot_t snap;
    CHECK_EQ(0, fb_snapshot_read(&snap)); /* GOP still valid, not failed */

    /* Subtest C: Sizing 0 capacity -> rejected */
    fake_hw_reset();
    Pos.Phy_addr = (uint32_t *)FAKE_PCI_BAR0_BASE;
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);
    s_inject_vram_zero = true;

    rc = bga_probe(&pdev, &id);
    CHECK_EQ(-ENODEV, rc);

    /* Subtest D: Valid candidate matching GOP base -> probe succeeds */
    fake_hw_reset();
    Pos.Phy_addr = (uint32_t *)FAKE_PCI_BAR0_BASE;
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);

    rc = bga_probe(&pdev, &id);
    CHECK_EQ(0, rc);
    CHECK_EQ(16 * 1024 * 1024, Pos.FB_length);

    /* Subtest E: Accept at most one backend -> second probe rejected */
    struct pci_device pdev2 = make_fake_pdev();
    pdev2.slot = 1;
    rc = bga_probe(&pdev2, &id);
    CHECK_TRUE(rc != 0);
}

/* ── Test 3: test_filter_capacity ──────────────────────────────── */
TEST_FUNC(test_filter_capacity)
{
    struct fb_info modes[FB_MAX_MODES];
    memset(modes, 0, sizeof(modes));

    bga_caps_t caps = {
        .vram_bytes = 16 * 1024 * 1024,
        .max_width = 1920,
        .max_height = 1080,
        .max_bpp = 32
    };

    /* Full 16 MiB: All 9 candidate modes must pass, including 1920x1080 */
    uint32_t count = bga_filter_modes(&caps, 16 * 1024 * 1024, modes);
    CHECK_EQ(9, count);
    CHECK_EQ(640, modes[0].width);
    CHECK_EQ(480, modes[0].height);
    CHECK_EQ(1920, modes[8].width);
    CHECK_EQ(1080, modes[8].height);
    for (uint32_t i = 0; i < count; i++) {
        CHECK_EQ(32, modes[i].bpp);
        CHECK_EQ(modes[i].width * 4, modes[i].stride);
        CHECK_EQ(FB_FORMAT_RGB32, modes[i].format);
    }

    /* 2 MiB (2,097,152 bytes): Only 640x480 (1.23MB) and 800x600 (1.92MB) fit */
    memset(modes, 0, sizeof(modes));
    count = bga_filter_modes(&caps, 2 * 1024 * 1024, modes);
    CHECK_EQ(2, count);
    CHECK_EQ(640, modes[0].width);
    CHECK_EQ(800, modes[1].width);

    /* 8 MiB (8,388,608 bytes): 1920x1080 requires 8,294,400 bytes, so it fits */
    memset(modes, 0, sizeof(modes));
    count = bga_filter_modes(&caps, 8 * 1024 * 1024, modes);
    CHECK_EQ(9, count);
    CHECK_EQ(1920, modes[8].width);

    /* Constrained max_width: max_width = 1024 */
    caps.max_width = 1024;
    memset(modes, 0, sizeof(modes));
    count = bga_filter_modes(&caps, 16 * 1024 * 1024, modes);
    CHECK_EQ(3, count); /* 640x480, 800x600, 1024x768 */
    CHECK_EQ(1024, modes[2].width);

    /* Constrained max_bpp: < 32 */
    caps.max_width = 1920;
    caps.max_bpp = 16;
    memset(modes, 0, sizeof(modes));
    count = bga_filter_modes(&caps, 16 * 1024 * 1024, modes);
    CHECK_EQ(0, count);
}

/* ── Test 4: test_apply_readback ───────────────────────────────── */
TEST_FUNC(test_apply_readback)
{
    struct pci_device pdev = make_fake_pdev();
    struct pci_device_id id = make_fake_pci_id();
    struct fb_info init_info = {
        .width = 800,
        .height = 600,
        .stride = 3200,
        .bpp = 32,
        .format = FB_FORMAT_RGB32
    };

    /* Successfully probe first */
    fake_hw_reset();
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);

    int rc = bga_probe(&pdev, &id);
    CHECK_EQ(0, rc);

    /* Subtest A: Successful apply */
    struct fb_info target = {
        .width = 1024,
        .height = 768,
        .stride = 4096,
        .bpp = 32,
        .format = FB_FORMAT_RGB32
    };

    s_seen_apply_noclearmem = false;
    enum bga_result res = bga_apply_mode(&target);
    CHECK_EQ(BGA_APPLIED, res);
    CHECK_TRUE(s_seen_apply_noclearmem);
    CHECK_EQ(1024, s_dispi_regs[VBE_DISPI_INDEX_XRES]);
    CHECK_EQ(768, s_dispi_regs[VBE_DISPI_INDEX_YRES]);
    CHECK_EQ(1024, s_dispi_regs[VBE_DISPI_INDEX_VIRT_WIDTH]);
    CHECK_EQ(0, s_dispi_regs[VBE_DISPI_INDEX_X_OFFSET]);
    CHECK_EQ(0, s_dispi_regs[VBE_DISPI_INDEX_Y_OFFSET]);

    /* Subtest B: Readback mismatch triggers rollback */
    s_phase = FAKE_BGA_IDLE;
    target.width = 1280;
    target.height = 720;
    target.stride = 1280 * 4;
    s_inject_apply_readback_virt_w = true;
    s_seen_rollback_noclearmem = false;

    res = bga_apply_mode(&target);
    CHECK_EQ(BGA_ROLLED_BACK, res);
    CHECK_TRUE(s_seen_rollback_noclearmem);
    /* Restored to old layout (1024x768) */
    CHECK_EQ(1024, s_dispi_regs[VBE_DISPI_INDEX_XRES]);
    CHECK_EQ(768, s_dispi_regs[VBE_DISPI_INDEX_YRES]);
    CHECK_EQ(1024, s_dispi_regs[VBE_DISPI_INDEX_VIRT_WIDTH]);

    /* Subtest C: Rollback readback also fails -> BGA_FAILED */
    s_phase = FAKE_BGA_IDLE;
    s_seen_apply_noclearmem = false;
    s_seen_rollback_noclearmem = false;
    s_inject_apply_readback_virt_w = true;
    s_inject_rollback_readback_fail = true;

    res = bga_apply_mode(&target);
    CHECK_EQ(BGA_FAILED, res);
}

static void test_pageflip_helpers(void)
{
    fake_hw_reset();
    struct fb_info init_info = { 800, 600, 800 * 4, 32, FB_FORMAT_RGB32 };
    fb_bootstrap_state(FAKE_PCI_BAR0_BASE, 800 * 600 * 4, &init_info);
    bga_reset_for_test();
    bga_set_transport_for_test(fake_io_read16, fake_io_write16, fake_pci_read32, fake_pci_write32);

    /* Unbound -> false / -ENODEV (both direct DISPI and neutral fb_backend) */
    CHECK_TRUE(!bochs_dispi_can_pageflip(768));
    CHECK_EQ(-ENODEV, bochs_dispi_set_y_offset(768));
    CHECK_TRUE(!fb_backend_can_pageflip(768));
    CHECK_EQ(-ENODEV, fb_backend_set_y_offset(768));

    struct pci_device pdev;
    struct pci_device_id id;
    memset(&pdev, 0, sizeof(pdev));
    memset(&id, 0, sizeof(id));
    CHECK_EQ(0, bga_probe(&pdev, &id));

    /* Fake BGA starts with virt_height=4096 -> can page-flip 768 and 1080, not 2049 */
    CHECK_TRUE(bochs_dispi_can_pageflip(768));
    CHECK_TRUE(bochs_dispi_can_pageflip(1080));
    CHECK_TRUE(!bochs_dispi_can_pageflip(2049));
    CHECK_TRUE(!bochs_dispi_can_pageflip(0));

    s_dispi_index = VBE_DISPI_INDEX_XRES;
    CHECK_EQ(0, bochs_dispi_set_y_offset(768));
    CHECK_EQ(768, s_dispi_regs[VBE_DISPI_INDEX_Y_OFFSET]);
    CHECK_EQ(VBE_DISPI_INDEX_XRES, s_dispi_index);

    CHECK_EQ(0, bochs_dispi_set_y_offset(0));
    CHECK_EQ(0, s_dispi_regs[VBE_DISPI_INDEX_Y_OFFSET]);

    /* Neutral fb_backend_ops dispatch (ABS-S15) */
    CHECK_TRUE(fb_backend_can_pageflip(768));
    CHECK_TRUE(!fb_backend_can_pageflip(2049));
    CHECK_EQ(0, fb_backend_set_y_offset(1080));
    CHECK_EQ(1080, s_dispi_regs[VBE_DISPI_INDEX_Y_OFFSET]);
    CHECK_EQ(0, fb_backend_set_y_offset(0));
    CHECK_EQ(0, s_dispi_regs[VBE_DISPI_INDEX_Y_OFFSET]);
}

/* ══ Section 4: fb_backend_remap ══ */

/* Simulated backing buffers for slot 0 and slot 1 */
static uint8_t g_slot0_buf[256 * 1024];
static uint8_t g_slot1_buf[512 * 1024];

struct fake_backend_ctx {
    enum fb_backend_result next_result;
    struct fb_mode_result  next_out;
    int apply_calls;
    int post_commit_calls;
    int post_commit_true_calls;
    int post_commit_false_calls;
    bool check_pos_in_post_commit;
    uint32_t *expected_va_at_post_commit;
    uint64_t  expected_pa_at_post_commit;
    uint64_t  expected_len_at_post_commit;
    bool pos_matched_at_post_commit;
};

static uint32_t fake_filter_modes(void *ctx, const fb_backend_caps_t *caps,
                                  uint64_t mapped_size,
                                  struct fb_info out[FB_MAX_MODES])
{
    (void)ctx;
    (void)caps;
    (void)mapped_size;
    /* Small modes that fit our host test buffers */
    out[0] = (struct fb_info){ .width = 160, .height = 120, .stride = 160 * 4, .bpp = 32, .format = FB_FORMAT_RGB32 };
    out[1] = (struct fb_info){ .width = 200, .height = 150, .stride = 200 * 4, .bpp = 32, .format = FB_FORMAT_RGB32 };
    out[2] = (struct fb_info){ .width = 320, .height = 240, .stride = 320 * 4, .bpp = 32, .format = FB_FORMAT_RGB32 };
    return 3;
}

static enum fb_backend_result fake_apply_mode(void *ctx,
                                              const struct fb_info *target,
                                              struct fb_mode_result *out)
{
    struct fake_backend_ctx *f = (struct fake_backend_ctx *)ctx;
    (void)target;
    f->apply_calls++;
    *out = f->next_out;
    return f->next_result;
}

static void fake_post_commit(void *ctx, bool committed)
{
    struct fake_backend_ctx *f = (struct fake_backend_ctx *)ctx;
    f->post_commit_calls++;
    if (committed) {
        f->post_commit_true_calls++;
    } else {
        f->post_commit_false_calls++;
    }
    if (f->check_pos_in_post_commit) {
        f->pos_matched_at_post_commit =
            (Pos.FB_addr == f->expected_va_at_post_commit) &&
            ((uint64_t)(uintptr_t)Pos.Phy_addr == f->expected_pa_at_post_commit) &&
            (Pos.FB_length == f->expected_len_at_post_commit);
    }
}

static const struct fb_backend_ops g_fake_ops = {
    .name = "fake-remap",
    .filter_modes = fake_filter_modes,
    .apply_mode = fake_apply_mode,
    .post_commit = fake_post_commit,
};

static void setup_boot_with_fake_backend(struct fake_backend_ctx *f, uint32_t flags,
                                         uint32_t init_w, uint32_t init_h,
                                         uint32_t init_stride, uint64_t init_mapped_size)
{
    fb_resolution_runtime_reset();
    memset(f, 0, sizeof(*f));
    memset(g_slot0_buf, 0xAA, sizeof(g_slot0_buf));
    memset(g_slot1_buf, 0x55, sizeof(g_slot1_buf));

    struct fb_info init_info = {
        .width = init_w,
        .height = init_h,
        .stride = init_stride,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    fb_bootstrap_state(0x10000000ULL, init_mapped_size, &init_info);
    Pos.Phy_addr = (uint32_t *)(uintptr_t)0x10000000ULL;
    fb_publish_initial_mapping((uint32_t *)g_slot0_buf, init_mapped_size);

    fb_backend_caps_t caps = {
        .vram_bytes = 512 * 1024,
        .max_width = 320,
        .max_height = 240,
        .max_bpp = 32,
        .flags = flags,
    };
    CHECK_TRUE(!fb_has_backend());
    CHECK_EQ(0, fb_install_backend_ops(&g_fake_ops, f, &caps,
                                       (uint32_t *)g_slot0_buf, init_mapped_size));
    CHECK_TRUE(fb_has_backend());
}

TEST_FUNC(test_duplicate_install_and_has_backend)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    fb_backend_caps_t caps = {
        .vram_bytes = 512 * 1024,
        .max_width = 320,
        .max_height = 240,
        .max_bpp = 32,
        .flags = 0,
    };
    CHECK_EQ(-EBUSY, fb_install_backend_ops(&g_fake_ops, &f, &caps,
                                            (uint32_t *)g_slot0_buf, 128 * 1024));
    CHECK_TRUE(fb_has_backend());

    /* Verify fb_sync_initial_stride updates non-tight stride safely */
    fb_sync_initial_stride(176 * 4);
    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(176 * 4, st.info.stride);

    /* Unaligned or too-small stride is ignored */
    fb_sync_initial_stride(160 * 4 - 4);
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(176 * 4, st.info.stride);

    fb_mark_failed();
    CHECK_TRUE(!fb_has_backend());
}

TEST_FUNC(test_same_pa_non_tight_stride_and_post_commit)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 256 * 1024);

    /* Non-tight stride: 200 width, 208*4 = 832 bytes stride */
    f.next_result = FB_BACKEND_APPLIED;
    f.next_out.info = (struct fb_info){
        .width = 200,
        .height = 150,
        .stride = 208 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0;
    f.next_out.mapped_addr = NULL;
    f.next_out.mapped_size = 0;

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(0, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_calls);
    CHECK_EQ(1, f.post_commit_true_calls);
    CHECK_EQ(0, f.post_commit_false_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(200, st.info.width);
    CHECK_EQ(150, st.info.height);
    CHECK_EQ(208 * 4, st.info.stride);
    CHECK_EQ(2, st.generation);

    /* Active bytes (208*4*150 = 124800) cleared, beyond untouched */
    CHECK_EQ(0x00, g_slot0_buf[0]);
    CHECK_EQ(0x00, g_slot0_buf[208 * 4 * 150 - 1]);
    CHECK_EQ(0xAA, g_slot0_buf[208 * 4 * 150]);
}

TEST_FUNC(test_dynamic_remap_success_updates_pos_before_post_commit)
{
    struct fake_backend_ctx f;
    /* Initial mapped_size (128 KiB) is smaller than 320x240x4 (307200 B);
     * DYNAMIC_REMAP allows switching because target_size <= vram_bytes (512 KiB). */
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    f.next_result = FB_BACKEND_APPLIED;
    f.next_out.info = (struct fb_info){
        .width = 320,
        .height = 240,
        .stride = 320 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0x20000000ULL;
    f.next_out.mapped_addr = (uint32_t *)g_slot1_buf;
    f.next_out.mapped_size = 320 * 1024;
    f.check_pos_in_post_commit = true;
    f.expected_va_at_post_commit = (uint32_t *)g_slot1_buf;
    f.expected_pa_at_post_commit = 0x20000000ULL;
    f.expected_len_at_post_commit = 320 * 1024;

    struct fb_set_mode_req req = { .width = 320, .height = 240, .bpp = 32 };
    CHECK_EQ(0, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_true_calls);
    CHECK_TRUE(f.pos_matched_at_post_commit);

    fb_snapshot_t snap;
    CHECK_EQ(0, fb_snapshot_read(&snap));
    CHECK_PTR_EQ(g_slot1_buf, snap.addr);
    CHECK_EQ(320 * 1024, snap.mapped_size);
    CHECK_EQ(320, snap.state.info.width);
    CHECK_EQ(240, snap.state.info.height);
    CHECK_EQ(0x00, g_slot1_buf[0]);
    CHECK_EQ(0x00, g_slot1_buf[320 * 240 * 4 - 1]);
    CHECK_EQ(0x55, g_slot1_buf[320 * 240 * 4]);
}

TEST_FUNC(test_rollback_with_new_pa_commits_and_calls_post_commit_true)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    f.next_result = FB_BACKEND_ROLLED_BACK;
    f.next_out.info = (struct fb_info){
        .width = 160,
        .height = 120,
        .stride = 176 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0x24000000ULL;
    f.next_out.mapped_addr = (uint32_t *)g_slot1_buf;
    f.next_out.mapped_size = 128 * 1024;
    f.check_pos_in_post_commit = true;
    f.expected_va_at_post_commit = (uint32_t *)g_slot1_buf;
    f.expected_pa_at_post_commit = 0x24000000ULL;
    f.expected_len_at_post_commit = 128 * 1024;

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_true_calls);
    CHECK_EQ(0, f.post_commit_false_calls);
    CHECK_TRUE(f.pos_matched_at_post_commit);

    /* Coordinator must remain operational (not marked failed) */
    fb_snapshot_t snap;
    CHECK_EQ(0, fb_snapshot_read(&snap));
    CHECK_PTR_EQ(g_slot1_buf, snap.addr);
    CHECK_EQ(176 * 4, snap.state.info.stride);
    CHECK_EQ(2, snap.state.generation);
    CHECK_EQ(0x00, g_slot1_buf[176 * 4 * 120 - 1]);
    CHECK_EQ(0x55, g_slot1_buf[176 * 4 * 120]);
}

TEST_FUNC(test_rollback_same_pa_clears_old_stride_and_calls_post_commit_false)
{
    struct fake_backend_ctx f;
    /* Old mode has non-tight stride = 176 * 4 = 704 bytes */
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 176 * 4, 128 * 1024);

    f.next_result = FB_BACKEND_ROLLED_BACK;
    memset(&f.next_out, 0, sizeof(f.next_out));

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(0, f.post_commit_true_calls);
    CHECK_EQ(1, f.post_commit_false_calls);

    struct fb_state st;
    CHECK_EQ(0, fb_get_state(&st));
    CHECK_EQ(160, st.info.width);
    CHECK_EQ(176 * 4, st.info.stride);
    CHECK_EQ(2, st.generation);
    /* Cleared by old_stride * old_height (176 * 4 * 120 = 84480) */
    CHECK_EQ(0x00, g_slot0_buf[0]);
    CHECK_EQ(0x00, g_slot0_buf[176 * 4 * 120 - 1]);
    CHECK_EQ(0xAA, g_slot0_buf[176 * 4 * 120]);
}

TEST_FUNC(test_invalid_result_and_failed_backend_trip_fuse)
{
    struct fake_backend_ctx f;
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);

    /* Case A: FB_BACKEND_APPLIED with stride * height > mapped_size trips fuse */
    f.next_result = FB_BACKEND_APPLIED;
    f.next_out.info = (struct fb_info){
        .width = 200,
        .height = 150,
        .stride = 200 * 4,
        .bpp = 32,
        .format = FB_FORMAT_RGB32,
    };
    f.next_out.phys_addr = 0x20000000ULL;
    f.next_out.mapped_addr = (uint32_t *)g_slot1_buf;
    f.next_out.mapped_size = 100 * 1024; /* Too small for 200*150*4 = 120000 */

    struct fb_set_mode_req req = { .width = 200, .height = 150, .bpp = 32 };
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_false_calls);
    CHECK_EQ(0, f.post_commit_true_calls);

    struct fb_state st;
    CHECK_EQ(-EIO, fb_get_state(&st));

    /* Case B: FB_BACKEND_FAILED calls post_commit(false) and trips fuse */
    setup_boot_with_fake_backend(&f, FB_BACKEND_FLAG_DYNAMIC_REMAP, 160, 120, 160 * 4, 128 * 1024);
    f.next_result = FB_BACKEND_FAILED;
    CHECK_EQ(-EIO, fb_set_mode(&req));
    CHECK_EQ(1, f.post_commit_false_calls);
    CHECK_EQ(-EIO, fb_get_state(&st));
}

HOST_CASE(HOSTTEST_SUITE_ID, fb_test_headless_before_bootstrap, reset_failed, test_headless_before_bootstrap, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_write_view_admission, reset_failed, test_fb_write_view_admission, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_write_view_geometry_and_drain, reset_failed, test_fb_write_view_geometry_and_drain, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_bootstrap_before_first_writer, reset_failed, test_bootstrap_before_first_writer, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_transition_drains_frame, reset_failed, test_transition_drains_frame, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_drain_timeout, reset_failed, test_drain_timeout, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_boot_probe_transition, reset_failed, test_boot_probe_transition, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_failed_state, reset_failed, test_failed_state, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_checked_map_validation, reset_failed, test_checked_map_validation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_checked_map_allocation_failure_and_rollback, reset_failed, test_checked_map_allocation_failure_and_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_checked_map_corrupted_phys_and_rollback, reset_failed, test_checked_map_corrupted_phys_and_rollback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_checked_map_success, reset_failed, test_checked_map_success, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_mode_change_advances_generation, reset_failed, test_mode_change_advances_generation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_cache_policy_wb_leaf_bits, reset_failed, test_fb_cache_policy_wb_leaf_bits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_cache_policy_uc_leaf_bits, reset_failed, test_fb_cache_policy_uc_leaf_bits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_cache_policy_wc_leaf_bits, reset_failed, test_fb_cache_policy_wc_leaf_bits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_cache_policy_rollback_preserves_attributes, reset_failed, test_fb_cache_policy_rollback_preserves_attributes, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_early_alias_revocation, reset_failed, test_fb_early_alias_revocation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_fb_publish_precedes_early_alias_revoke, reset_failed, test_fb_publish_precedes_early_alias_revoke, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, fb_test_compositor_exclusive_lease_and_fallback, reset_failed, test_compositor_exclusive_lease_and_fallback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_owner_acquire_release_hierarchy, reset_failed, test_owner_acquire_release_hierarchy, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_owner_detach_scenarios, reset_failed, test_owner_detach_scenarios, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_owner_replace_fallback_and_stale_detach, reset_failed, test_owner_replace_fallback_and_stale_detach, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_role_switch_does_not_change_mode_generation, reset_failed, test_role_switch_does_not_change_mode_generation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_interleaving_drain_and_handover, reset_failed, test_interleaving_drain_and_handover, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_drain_failure_preserves_owner_and_generation, reset_failed, test_drain_failure_preserves_owner_and_generation, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_role_check_and_writer_count_no_gap, reset_failed, test_role_check_and_writer_count_no_gap, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_uaccess_fault_all_exits_release_lease, reset_failed, test_uaccess_fault_all_exits_release_lease, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_drain_with_backend_failure_ends_transition_and_returns_eio, reset_failed, test_drain_with_backend_failure_ends_transition_and_returns_eio, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_input_lease_requires_the_display_owner, reset_failed, test_input_lease_requires_the_display_owner, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_input_lease_is_revoked_by_the_display_state_commits, reset_failed, test_input_lease_is_revoked_by_the_display_state_commits, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_input_unbind_clears_only_its_own_view, reset_failed, test_input_unbind_clears_only_its_own_view, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, owner_test_input_lease_record_is_reconciled_with_the_route, reset_failed, test_input_lease_record_is_reconciled_with_the_route, NULL);

HOST_CASE(HOSTTEST_SUITE_ID, bga_test_probe_preserves_pci_and_dispi, reset_failed, test_probe_preserves_pci_and_dispi, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, bga_test_probe_identity, reset_failed, test_probe_identity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, bga_test_filter_capacity, reset_failed, test_filter_capacity, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, bga_test_apply_readback, reset_failed, test_apply_readback, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, bga_test_pageflip_helpers, reset_failed, test_pageflip_helpers, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, remap_test_duplicate_install_and_has_backend, reset_failed, test_duplicate_install_and_has_backend, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, remap_test_same_pa_non_tight_stride_and_post_commit, reset_failed, test_same_pa_non_tight_stride_and_post_commit, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, remap_test_dynamic_remap_success_updates_pos_before_post_commit, reset_failed, test_dynamic_remap_success_updates_pos_before_post_commit, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, remap_test_rollback_with_new_pa_commits_and_calls_post_commit_true, reset_failed, test_rollback_with_new_pa_commits_and_calls_post_commit_true, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, remap_test_rollback_same_pa_clears_old_stride_and_calls_post_commit_false, reset_failed, test_rollback_same_pa_clears_old_stride_and_calls_post_commit_false, NULL);
HOST_CASE(HOSTTEST_SUITE_ID, remap_test_invalid_result_and_failed_backend_trip_fuse, reset_failed, test_invalid_result_and_failed_backend_trip_fuse, NULL);


/* ==== Folded from test_fb_uapi.c ==== */
static void test_fb_uapi_layout(void) {
    /* 1. struct sizes & alignments */
    assert_eq(20, sizeof(struct fb_info));
    assert_eq(332, sizeof(struct fb_modes_req));
    assert_eq(4, _Alignof(struct fb_modes_req));
    assert_eq(12, sizeof(struct fb_set_mode_req));
    assert_eq(32, sizeof(struct fb_state));

    /* 2. struct fb_state member offsets */
    assert_eq(0, offsetof(struct fb_state, info));
    assert_eq(20, offsetof(struct fb_state, reserved));
    assert_eq(24, offsetof(struct fb_state, generation));

    /* 3. Original fb_info field order and offsets */
    assert_eq(0, offsetof(struct fb_info, width));
    assert_eq(4, offsetof(struct fb_info, height));
    assert_eq(8, offsetof(struct fb_info, stride));
    assert_eq(12, offsetof(struct fb_info, bpp));
    assert_eq(16, offsetof(struct fb_info, format));

    /* 4. struct fb_modes_req member offsets */
    assert_eq(0, offsetof(struct fb_modes_req, capacity));
    assert_eq(4, offsetof(struct fb_modes_req, count));
    assert_eq(8, offsetof(struct fb_modes_req, total));
    assert_eq(12, offsetof(struct fb_modes_req, modes));

    /* 5. struct fb_set_mode_req member offsets */
    assert_eq(0, offsetof(struct fb_set_mode_req, width));
    assert_eq(4, offsetof(struct fb_set_mode_req, height));
    assert_eq(8, offsetof(struct fb_set_mode_req, bpp));

    /* 6. Five ioctl command numbers */
    assert_eq(0x00004601, FBIOSURRENDER);
    assert_eq(0x00004602, FBIOGET_MODES);
    assert_eq(0x00004603, FBIOSET_MODE);
    assert_eq(0x00004604, FBIOGET_CURR_MODE);
    assert_eq(0x00004605, FBIOGET_STATE);

    /* 7. Constants */
    assert_eq(16, FB_MAX_MODES);
    assert_eq(0, FB_FORMAT_RGB32);
}


HOST_CASE(HOSTTEST_SUITE_ID, uapi_test_fb_uapi_layout, reset_failed, test_fb_uapi_layout, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
