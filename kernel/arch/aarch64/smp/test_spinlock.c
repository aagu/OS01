/* Boot-only shared spinlock test. SMP startup owns initialization and
 * AP lifecycle; this file owns iterations and BSP result verification. */
#include <stdint.h>
#include <stdbool.h>
#include <arch/cpu.h>
#include <arch/aarch64/spinlock.h>
#include <arch/aarch64/boot_log.h>
#include <arch/aarch64/smp.h>
#include <arch/aarch64/boot_percpu.h>
#include <arch/aarch64/reg.h>
#include <lib/cpumask.h>

/* Historical contract for the small (<= 8) topologies.  Above 8 cores the
 * per-core budget drops to a small fixed baseline so a 65-core boot does
 * not spend minutes inside this boot self-test (spec §3.3.1). */
#define ITERATIONS_PER_CORE_SMALL 1000000U
#define ITERATIONS_PER_CORE_LARGE 1024U
#define LARGE_TOPOLOGY_CORES      8U

/* Published by the BSP, read by the APs (same value, spec §3.3.1). */
volatile uint32_t benchmark_iterations;

void test_spinlock(void)
{
    static spinlock_T lock;
    static uint64_t counter;
    spin_init(&lock);
    counter = 0;
    for (uint32_t i = 0; i < ITERATIONS_PER_CORE_SMALL; ++i) {
        spin_lock(&lock);
        ++counter;
        spin_unlock(&lock);
    }
    if (!spin_trylock(&lock)) {
        log_err("[spinlock] single-core FAIL trylock=0\n");
        return;
    }
    ++counter;
    spin_unlock(&lock);
    uint64_t flags = spin_lock_irqsave(&lock);
    ++counter;
    spin_unlock_irqrestore(&lock, flags);
    if (counter == 1000002)
        log_info("[spinlock] single-core 1M PASS\n");
    else
        log_err("[spinlock] single-core FAIL\n");
}

void smp_bench_iter(uint32_t cpu_id, uint32_t iterations)
{
    for (uint32_t i = 0; i < iterations; ++i) {
        spin_lock(&bench_lock);
        /* A plain increment protected only by the lock: lost updates
         * are observable in the final N * 1000000 total. */
        benchmark_total = benchmark_total + 1;
        spin_unlock(&bench_lock);
    }
    bench_done_set(cpu_id, 1);
}

bool test_spinlock_smp(uint32_t active)
{
    if (!active || benchmark_capacity < active) {
        log_err("[spinlock] status=FAIL reason=invalid-active\n");
        return false;
    }
    uint64_t hz = cntfrq_el0();
    if (!hz || hz > UINT64_MAX / 30) {
        log_err("[spinlock] status=FAIL reason=invalid-frequency\n");
        return false;
    }
    /* Main supplies the frozen, complete topology. Check the command
     * lifecycle again before releasing anyone, including repeated calls. */
    for (uint32_t id = 0; id < active; ++id) {
        if (boot_online_get(id) != 1 || bench_done_get(id) != 0 ||
            boot_go_get(id) != AARCH64_BOOT_GO_WAIT) {
            log_err("[spinlock] status=FAIL reason=invalid-lifecycle\n");
            return false;
        }
    }
    cpumask_t done = {0};
    cpumask_t expected = {0};
    if (cpumask_alloc_n(&done, active) != 0 ||
        cpumask_alloc_n(&expected, active) != 0) {
        log_err("[spinlock] status=FAIL reason=no-memory\n");
        if (done.bits) cpumask_free(&done);
        if (expected.bits) cpumask_free(&expected);
        return false;
    }
    cpumask_zero(&done);
    cpumask_set_all(&expected);

    const uint32_t iterations = active > LARGE_TOPOLOGY_CORES
                              ? ITERATIONS_PER_CORE_LARGE
                              : ITERATIONS_PER_CORE_SMALL;
    /* Publish the shared budget BEFORE releasing the APs so BSP and AP
     * read the same value. */
    benchmark_iterations = iterations;
    __atomic_thread_fence(__ATOMIC_RELEASE);

    const uint64_t start = arch_cycle_counter();
    for (uint32_t id = 1; id < active; ++id)
        boot_go_set(id, AARCH64_BOOT_GO_TEST);

    /* Main only invokes this function for the fully acknowledged set,
     * whose logical BSP is always slot zero. */
    smp_bench_iter(0, iterations);
    bool timed_out = false;
    while (!cpumask_equal(&done, &expected)) {
        for (uint32_t id = 0; id < active; ++id)
            if (bench_done_get(id)) cpumask_set(id, &done);
        if ((uint64_t)(arch_cycle_counter() - start) >= hz * 30) {
            timed_out = true;
            break;
        }
        if (cpumask_equal(&done, &expected)) break;
        arch_cpu_pause();
    }

    uint32_t total = 0;
    if (!timed_out) {
        /* No pause or UART output between acquiring all done ACKs and
         * this final deadline check. Snapshot the total before logging. */
        if ((uint64_t)(arch_cycle_counter() - start) >= hz * 30) {
            timed_out = true;
        } else {
            spin_lock(&bench_lock);
            total = benchmark_total;
            spin_unlock(&bench_lock);
        }
    }
    for (uint32_t id = 0; id < active; ++id) {
        log_info("[spinlock] cpu=");
        kputu(id);
        log_info(" done=");
        kputu(cpumask_test(id, &done) ? iterations : 0);
        log_info("\n");
    }
    if (timed_out || !cpumask_equal(&done, &expected)) {
        /* A missing CPU may still own the lock. The watchdog handles a
         * lock stall inside the iterations; never add one after timeout. */
        log_err("[spinlock] total=unavailable status=FAIL reason=done-timeout\n");
        cpumask_free(&done);
        cpumask_free(&expected);
        return false;
    }
    bool passed = total == active * iterations;
    log_info("[spinlock] active=");
    kputu(active);
    log_info(" iterations=");
    kputu(iterations);
    log_info(" total=");
    kputu(total);
    if (passed) log_info(" status=PASS\n");
    else log_err(" status=FAIL\n");
    cpumask_free(&done);
    cpumask_free(&expected);
    return passed;
}
