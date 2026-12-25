/* kernel/selftest/test_sched_scan_wake.c — BSP single-scanner progress
 * acceptance for the x86_64 scheduling backend.
 *
 * Only the BSP scans the global blocker list (arch_sched_scan_blockers()
 * is cpu_id() == 0).  An AP waiter may still call blocker_wait(); the
 * BSP must discover its time-based condition when it expires and wake
 * it through task_wake()'s remote resched notification.  No explicit
 * wake is issued in either phase:
 *
 *   1. bsp-idle: the BSP halts between ticks (hlt with IRQs enabled)
 *      so CPU0's tick-driven schedule() on the interrupt-return path
 *      runs the scan and eventually wakes the AP waiter.  The late
 *      selftest runner itself is the BSP idle task, so it must not
 *      install a blocker; hlt is the idle wait here.
 *   2. bsp-busy: the BSP stays runnable in a spin loop with IRQs
 *      enabled (no voluntary schedule()); the timer interrupt return
 *      path invokes schedule() and the scan wakes the AP waiter.
 *
 * Registered as a late case when num_cpus >= 2 (selftest.c,
 * boot_late.c and arch_post_smp_selftest() share that condition).
 */
#if defined(OS01_SELFTEST) && !defined(__aarch64__)

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <arch/cpu.h>          /* cpu_id, arch_cpu_pause, arch_cpu_halt */
#include <arch/irq.h>          /* arch_local_irq_save/enable/restore */
#include <core/printk.h>       /* serial_printk */
#include <lib/cpumask.h>       /* num_cpus, cpumask_test */
#include <percpu/percpu.h>     /* percpu_data online/ipi_ready/scheduler_ok */
#include <sched/task.h>        /* kernel_thread_on_cpu, blocker_wait, current */
#include <time/timer.h>        /* jiffies */

#define SCAN_WAIT_DELAY_JIFFIES     25u   /* ~250 ms at 100 Hz */
#define SCAN_PHASE_TIMEOUT_JIFFIES 300u   /* ~3 s bound per phase */

static volatile uint64_t scan_deadline;
static volatile uint64_t scan_ready;
static volatile uint64_t scan_done;
static volatile uint64_t scan_done_jiffies;
static volatile uint64_t scan_rc;
static volatile uint64_t scan_cpu;
static volatile uint64_t scan_pin_ok;

static bool scan_deadline_reached(task_t *task)
{
    (void)task;
    uint64_t deadline = __atomic_load_n(&scan_deadline, __ATOMIC_ACQUIRE);
    return deadline != 0 && jiffies >= deadline;
}

static uint64_t scan_waiter(uint64_t arg)
{
    unsigned target = (unsigned)arg;
    bool pinned = cpu_id() == target &&
                  cpumask_test(target, &current->allowed_cpus);
    __atomic_store_n(&scan_cpu, (uint64_t)cpu_id(), __ATOMIC_RELEASE);
    __atomic_store_n(&scan_pin_ok, pinned ? 1u : 0u, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_ready, 1, __ATOMIC_RELEASE);

    int rc = blocker_wait(scan_deadline_reached, BLOCKER_NANOSLEEP, false);
    __atomic_store_n(&scan_done_jiffies, jiffies, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_rc, (uint64_t)(int64_t)rc, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_done, 1, __ATOMIC_RELEASE);
    return 0;
}

static int scan_wait_ge(volatile uint64_t *slot, uint64_t want, uint64_t timeout)
{
    uint64_t until = jiffies + timeout;
    while (__atomic_load_n(slot, __ATOMIC_ACQUIRE) < want) {
        if (jiffies >= until)
            return -1;
        arch_cpu_pause();
    }
    return 0;
}

static void scan_reset(void)
{
    __atomic_store_n(&scan_deadline, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_done_jiffies, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_rc, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_cpu, UINT64_MAX, __ATOMIC_RELEASE);
    __atomic_store_n(&scan_pin_ok, 0, __ATOMIC_RELEASE);
}

static void scan_cleanup_waiter(void)
{
    __atomic_store_n(&scan_deadline, jiffies + 1, __ATOMIC_RELEASE);
    (void)scan_wait_ge(&scan_done, 1, SCAN_PHASE_TIMEOUT_JIFFIES);
}

static int scan_phase(const char *name, unsigned target, bool bsp_idle)
{
    scan_reset();
    if (kernel_thread_on_cpu(scan_waiter, (uint64_t)target, target) < 0) {
        serial_printk("[selftest] sched_scan: phase=%s target=%u spawn_failed FAIL\n",
                      name, target);
        return -1;
    }
    if (scan_wait_ge(&scan_ready, 1, SCAN_PHASE_TIMEOUT_JIFFIES) != 0) {
        serial_printk("[selftest] sched_scan: phase=%s target=%u ready_timeout FAIL\n",
                      name, target);
        scan_cleanup_waiter();
        return -1;
    }
    if (!__atomic_load_n(&scan_pin_ok, __ATOMIC_ACQUIRE) ||
        __atomic_load_n(&scan_cpu, __ATOMIC_ACQUIRE) != target) {
        serial_printk("[selftest] sched_scan: phase=%s target=%u ran_on=%llu pin_ok=%llu FAIL\n",
                      name, target,
                      (unsigned long long)__atomic_load_n(&scan_cpu, __ATOMIC_ACQUIRE),
                      (unsigned long long)__atomic_load_n(&scan_pin_ok, __ATOMIC_ACQUIRE));
        scan_cleanup_waiter();
        return -1;
    }

    uint64_t deadline = jiffies + SCAN_WAIT_DELAY_JIFFIES;
    __atomic_store_n(&scan_deadline, deadline, __ATOMIC_RELEASE);

    uint64_t until = jiffies + SCAN_PHASE_TIMEOUT_JIFFIES;
    while (!__atomic_load_n(&scan_done, __ATOMIC_ACQUIRE) &&
           jiffies < until) {
        if (bsp_idle) {
            arch_local_irq_enable();
            arch_cpu_halt();
        } else {
            arch_cpu_pause();
        }
    }

    if (scan_wait_ge(&scan_done, 1, SCAN_PHASE_TIMEOUT_JIFFIES) != 0) {
        serial_printk("[selftest] sched_scan: phase=%s target=%u waiter_timeout FAIL\n",
                      name, target);
        scan_cleanup_waiter();
        return -1;
    }
    int64_t rc = (int64_t)__atomic_load_n(&scan_rc, __ATOMIC_ACQUIRE);
    uint64_t done_j = __atomic_load_n(&scan_done_jiffies, __ATOMIC_ACQUIRE);
    if (rc != 0 || done_j < deadline) {
        serial_printk("[selftest] sched_scan: phase=%s target=%u rc=%lld done_j=%llu deadline=%llu FAIL\n",
                      name, target, (long long)rc,
                      (unsigned long long)done_j,
                      (unsigned long long)deadline);
        return -1;
    }
    serial_printk("[selftest] sched_scan: phase=%s target=%u done_j=%llu deadline=%llu PASS\n",
                  name, target, (unsigned long long)done_j,
                  (unsigned long long)deadline);
    return 0;
}

int test_sched_scan_wake(void)
{
    if (num_cpus < 2U) {
        serial_printk("[selftest] sched_scan: single-cpu skip (num_cpus=%u)\n",
                      (unsigned)num_cpus);
        return 0;
    }
    if (cpu_id() != 0) {
        serial_printk("[selftest] sched_scan: runner cpu=%u not BSP FAIL\n",
                      (unsigned)cpu_id());
        return -1;
    }

    unsigned target = UINT32_MAX;
    for (unsigned i = 1; i < num_cpus; i++) {
        if (__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&percpu_data[i].ipi_ready, __ATOMIC_ACQUIRE) &&
            __atomic_load_n(&percpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE)) {
            target = i;
            break;
        }
    }
    if (target == UINT32_MAX) {
        serial_printk("[selftest] sched_scan: no ready AP skip (num_cpus=%u)\n",
                      (unsigned)num_cpus);
        return 0;
    }

    uint64_t irq_flags = arch_local_irq_save();
    arch_local_irq_enable();
    int rc = scan_phase("bsp-idle", target, true);
    if (rc == 0)
        rc = scan_phase("bsp-busy", target, false);
    arch_local_irq_restore(irq_flags);
    if (rc != 0)
        return -1;
    serial_printk("[selftest] sched_scan: target=%u phases=2 PASS\n", target);
    return 0;
}

#endif /* OS01_SELFTEST && !__aarch64__ */

#include <selftest/ktest.h>
#if defined(OS01_SELFTEST) && !defined(__aarch64__)
KTEST_CASE_EX(sched, sched_scan_wake, KTEST_PHASE_POST_SMP,
              KTEST_FLAG_X86_ONLY | KTEST_FLAG_MIN_2CPU,
              test_sched_scan_wake);
#endif
