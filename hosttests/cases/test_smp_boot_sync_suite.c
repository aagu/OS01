/* @os01-test
 * id: test_smp_boot_sync_suite
 * layer: host
 * subsystem: sched
 * timing: strict
 * tier: nightly
 * link: smp-boot-sync-suite
 * framework: none
 * scenarios: [smp.boot1.construction_host, smp.boot1.wait_helper_host]
 */
/* Aggregated BOOT-1 CPU lifecycle construction & x86 SMP bounded-wait host suite
 * (consolidates test_boot_cpu_lifecycle and test_x86_smp_boot_sync). */
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdlib.h>

#include <percpu/percpu.h>

void *kzalloc(size_t size) { return size ? calloc(1, size) : NULL; }

#include "test_framework.h"

/* Spy surface shared with the production object (see mock header). */
int boot_cpu_test_base_install_calls;
void *boot_cpu_test_last_base;

/* Consumer-side view: cross-CPU readers acquire, so the case reads the
 * same way a BSP waiter would. */
static uint32_t read_online(const percpu_t *cpu)
{
    return __atomic_load_n(&cpu->online, __ATOMIC_ACQUIRE);
}

static uint32_t read_scheduler_ok(const percpu_t *cpu)
{
    return __atomic_load_n(&cpu->scheduler_ok, __ATOMIC_ACQUIRE);
}

static void construct_cpu_stays_offline(void)
{
    TEST_SUITE("boot_cpu_lifecycle construct_cpu_stays_offline");

    percpu_init(1, 0x02);

    assert_true(read_online(&percpu_data[1]) == 0);
    assert_true(read_scheduler_ok(&percpu_data[1]) == 0);

    /* Identity scaffolding valid after construction. */
    assert_true(percpu_data[1].self == (uint64_t)&percpu_data[1]);
    assert_true(percpu_data[1].cpu_id == 1);
    assert_true(percpu_data[1].arch_processor_id == 0x02);

    /* Runqueue scaffolding valid: empty rbtree, unlocked rq_lock. */
    assert_true(percpu_data[1].run_queue.rb_node == NULL);
    assert_true(!spin_is_locked(&percpu_data[1].rq_lock));

    /* Construction is pure data preparation: no machine base install. */
    assert_true(boot_cpu_test_base_install_calls == 0);
}

static void construct_preserves_tail_layout(void)
{
    TEST_SUITE("boot_cpu_lifecycle construct_preserves_tail_layout");

    /* Sentinel-seed the tail and the online word on a never-published
     * entry, exactly like fresh BSS plus hypothetical stale state. */
    percpu_data[2].ipi_ready  = 0xABCD1234u;
    percpu_data[2].tlb_ack_gen = 0x55667788u;
    percpu_data[2].online      = 0xDEADBEEFu;

    percpu_init(2, 0x22);

    /* Runtime online is wiped: a constructed CPU is never online, and
     * no stale publication can leak through construction. */
    assert_true(read_online(&percpu_data[2]) == 0);
    assert_true(read_scheduler_ok(&percpu_data[2]) == 0);

    /* Tail keeps its one-shot publication semantics: the wipe skips it. */
    assert_true(percpu_data[2].ipi_ready  == 0xABCD1234u);
    assert_true(percpu_data[2].tlb_ack_gen == 0x55667788u);

    /* Layout pins from spec §4 invariant 2. */
    assert_true(sizeof(percpu_t) == 240);
    assert_true(sizeof(percpu_t) == PERCPU_DATA_SIZE);
    assert_true(offsetof(percpu_t, syscall_rsp0) == 208);
    assert_true(offsetof(percpu_t, syscall_user_rsp) == 216);
    assert_true(offsetof(percpu_t, ipi_ready) == sizeof(percpu_t) - 8);
    assert_true(offsetof(percpu_t, cpu_id) == 16);
}

static void ensure_percpu_table_once(void)
{
    static int inited = 0;
    if (!inited) {
        assert_eq(0, percpu_alloc_table(8u));
        inited = 1;
    }
    boot_cpu_test_base_install_calls = 0;
}

static void case_construct_cpu_stays_offline(void)
{
    ensure_percpu_table_once();
    construct_cpu_stays_offline();
}

static void case_construct_preserves_tail_layout(void)
{
    ensure_percpu_table_once();
    construct_preserves_tail_layout();
}

/* ── Aggregated from test_x86_smp_boot_sync.c ── */
#include <arch/x86_64/smp/boot_sync.h>


/* Spy surface shared with the production object. */
long boot_sync_test_pause_count;
long boot_sync_test_publish_at_pause;
uint32_t *boot_sync_test_flag;

static uint32_t test_flag;

static void reset_mock(uint32_t initial_flag_value)
{
    test_flag = initial_flag_value;
    boot_sync_test_flag = &test_flag;
    boot_sync_test_pause_count = 0;
    boot_sync_test_publish_at_pause = -1;
}

static void wait_initial_ready(void)
{
    TEST_SUITE("x86_smp_boot_sync wait_initial_ready");
    reset_mock(1);
    assert_true(x86_smp_wait_u32_acquire(&test_flag, 100) == true);
    assert_true(boot_sync_test_pause_count == 0);
}

static void wait_publish_on_first_pause(void)
{
    TEST_SUITE("x86_smp_boot_sync wait_publish_on_first_pause");
    reset_mock(0);
    boot_sync_test_publish_at_pause = 1;
    assert_true(x86_smp_wait_u32_acquire(&test_flag, 100) == true);
    assert_true(boot_sync_test_pause_count == 1);
}

static void wait_never_ready(void)
{
    TEST_SUITE("x86_smp_boot_sync wait_never_ready");
    reset_mock(0);
    assert_true(x86_smp_wait_u32_acquire(&test_flag, 5) == false);
    /* Exactly budget pauses, one per round. */
    assert_true(boot_sync_test_pause_count == 5);
}

static void wait_zero_budget(void)
{
    TEST_SUITE("x86_smp_boot_sync wait_zero_budget");
    reset_mock(1);   /* flag IS set — proves zero budget never reads it */
    assert_true(x86_smp_wait_u32_acquire(&test_flag, 0) == false);
    assert_true(boot_sync_test_pause_count == 0);
}

static void wait_last_check_ready(void)
{
    TEST_SUITE("x86_smp_boot_sync wait_last_check_ready");
    /* Publish after pause #(B-1): the final round's read sees it. */
    reset_mock(0);
    boot_sync_test_publish_at_pause = 4;
    assert_true(x86_smp_wait_u32_acquire(&test_flag, 5) == true);
    assert_true(boot_sync_test_pause_count == 4);
}

static void wait_publish_after_last_pause(void)
{
    TEST_SUITE("x86_smp_boot_sync wait_publish_after_last_pause");
    /* Publish exactly at the final pause: no read follows it, so the
     * helper must report failure despite the flag now being set. */
    reset_mock(0);
    boot_sync_test_publish_at_pause = 5;
    assert_true(x86_smp_wait_u32_acquire(&test_flag, 5) == false);
    assert_true(boot_sync_test_pause_count == 5);
    assert_true(__atomic_load_n(&test_flag, __ATOMIC_ACQUIRE) == 1);
}

static void wait_null_flag(void)
{
    TEST_SUITE("x86_smp_boot_sync wait_null_flag");
    reset_mock(0);
    boot_sync_test_flag = NULL;   /* mock must not deref either */
    assert_true(x86_smp_wait_u32_acquire(NULL, 5) == false);
    assert_true(boot_sync_test_pause_count == 0);
}

static void boot_sync_constants(void)
{
    TEST_SUITE("x86_smp_boot_sync constants");
    assert_true(X86_SMP_READY_SPIN_LIMIT == 5000000u);
}

HOST_CASE(smp_boot_sync_suite, construct_cpu_stays_offline, NULL, case_construct_cpu_stays_offline, NULL);
HOST_CASE(smp_boot_sync_suite, construct_preserves_tail_layout, NULL, case_construct_preserves_tail_layout, NULL);
HOST_CASE(smp_boot_sync_suite, wait_initial_ready, NULL, wait_initial_ready, NULL);
HOST_CASE(smp_boot_sync_suite, wait_publish_on_first_pause, NULL, wait_publish_on_first_pause, NULL);
HOST_CASE(smp_boot_sync_suite, wait_never_ready, NULL, wait_never_ready, NULL);
HOST_CASE(smp_boot_sync_suite, wait_zero_budget, NULL, wait_zero_budget, NULL);
HOST_CASE(smp_boot_sync_suite, wait_last_check_ready, NULL, wait_last_check_ready, NULL);
HOST_CASE(smp_boot_sync_suite, wait_publish_after_last_pause, NULL, wait_publish_after_last_pause, NULL);
HOST_CASE(smp_boot_sync_suite, wait_null_flag, NULL, wait_null_flag, NULL);
HOST_CASE(smp_boot_sync_suite, boot_sync_constants, NULL, boot_sync_constants, NULL);

HOST_CASE_MAIN(HOSTTEST_SUITE_ID)
