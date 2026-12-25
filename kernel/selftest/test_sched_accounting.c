#if defined(OS01_SELFTEST) && !defined(__aarch64__)
/* kernel/selftest/test_sched_accounting.c — per-CPU tick accounting
 * attribution across CPUs (monitor plan parked ⑥).
 *
 * The monitor QEMU suite verifies per-CPU busy/idle attribution only
 * through user-space /proc/stat epochs on a pinned spin workload: a
 * migration that completes inside one sampling window (sub-0.2 s) can
 * escape the epoch probe entirely.  This late selftest closes that gap
 * from inside the kernel, where the counters are observable at tick
 * granularity, and pins the contracts the monitor's delta math relies
 * on:
 *
 *   1. Attribution follows the workload: while a spin kthread pinned
 *      to CPU A advances its runtime_ticks, CPU A's busy_ticks advance
 *      and its idle_ticks freeze (the workload IS the only runnable
 *      task there); after it exits, idle_ticks resume.  Repeated with
 *      a second worker on CPU B — the "same workload shows up on a
 *      different CPU" shape the QEMU epoch probe can miss.
 *   2. Conservation: the busy deltas on the target CPUs track the
 *      workers' runtime_ticks deltas (each non-idle tick increments
 *      both) within bounds that absorb measurement skew and a small
 *      amount of stray activity, but not gross misattribution.
 *   3. Epoch idempotency: re-publishing the same tick-source
 *      parameters (sched_accounting_cpu_start with the same hz) must
 *      NOT move the epoch or reset the counters — user-space baseline
 *      math drops a whole history on a spurious epoch bump.
 *   4. Read API guards: out-of-range CPU and NULL out are -EINVAL.
 *
 * Runs as a late case (selftest_boot_run_late): the scheduler is live,
 * user-space init is parked on waitpid, and the target CPUs have no
 * other runnable work, so the target's busy delta is attributable to
 * the worker.  Registered for x86_64 only — accounting.c itself is
 * arch-neutral, but the aarch64 kernel source whitelist does not carry
 * this test's dependencies (monitor is x86_64-only in v1).
 */

#include <errno.h>
#include <stdint.h>

#include <arch/irq.h>
#include <arch/cpu.h>          /* cpu_id, arch_cpu_pause */
#include <core/printk.h>       /* serial_printk */
#include <lib/cpumask.h>       /* num_cpus */
#include <percpu/percpu.h>     /* percpu_data online/scheduler_ok */
#include <sched/accounting.h>  /* snapshots, cpu_start, read */
#include <sched/task.h>        /* kernel_thread_on_cpu, current, kthread_yield */
#include <time/timer.h>        /* jiffies */

#define ACC_DEADLINE_JIFFIES  300u   /* ~3 s at 100 Hz per bounded wait */
#define ACC_BUSY_MIN          10u   /* busy ticks that must land on target */
#define ACC_IDLE_SLACK         5u   /* tolerated stray activity on target */
#define ACC_SKEW_SLACK         8u   /* ready/exit store vs snapshot skew */
#define ACC_STRAY_BASE         8u   /* + 1/8 of busy_total below */

static volatile uint64_t acc_worker_ready;
static volatile uint64_t acc_worker_release;
static volatile uint64_t acc_worker_done;
static volatile uint64_t acc_worker_cpu;
static volatile uint64_t acc_rt_start;
static volatile uint64_t acc_rt_end;

static uint64_t acc_worker(uint64_t arg)
{
    (void)arg;
    __atomic_store_n(&acc_worker_cpu, cpu_id(), __ATOMIC_RELEASE);
    __atomic_store_n(&acc_rt_start,
                     __atomic_load_n(&current->runtime_ticks,
                                     __ATOMIC_RELAXED),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&acc_worker_ready, 1, __ATOMIC_RELEASE);

    uint64_t deadline = jiffies + ACC_DEADLINE_JIFFIES;
    while (!__atomic_load_n(&acc_worker_release, __ATOMIC_ACQUIRE) &&
           jiffies < deadline)
        kthread_yield();

    __atomic_store_n(&acc_rt_end,
                     __atomic_load_n(&current->runtime_ticks,
                                     __ATOMIC_RELAXED),
                     __ATOMIC_RELEASE);
    __atomic_store_n(&acc_worker_done, 1, __ATOMIC_RELEASE);
    return 0;
}

/* Bounded wait until *slot >= want (IRQs on; jiffies is the clock). */
static int acc_wait_ge(volatile uint64_t *slot, uint64_t want)
{
    uint64_t deadline = jiffies + ACC_DEADLINE_JIFFIES;
    while (__atomic_load_n(slot, __ATOMIC_ACQUIRE) < want) {
        if (jiffies >= deadline)
            return -1;
        arch_cpu_pause();
    }
    return 0;
}

/* Reset the worker handshake slots for one phase. */
static void acc_phase_reset(void)
{
    __atomic_store_n(&acc_worker_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&acc_worker_release, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&acc_worker_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&acc_worker_cpu, UINT64_MAX, __ATOMIC_RELEASE);
    __atomic_store_n(&acc_rt_start, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&acc_rt_end, 0, __ATOMIC_RELEASE);
}

/* Best-effort teardown for early-fail paths: release the worker and
 * wait for it to finish so no phase leaks a spinning kthread. */
static void acc_phase_abort(void)
{
    __atomic_store_n(&acc_worker_release, 1, __ATOMIC_RELEASE);
    (void)acc_wait_ge(&acc_worker_done, 1);
}

/* One attribution phase: pin a spin worker to `target`, watch busy
 * advance there while idle freezes, release it, and watch idle resume.
 * Returns 0 or -1 with a FAIL line naming the phase. */
static int acc_phase(unsigned target, const char *tag,
                     uint64_t *busy_out, uint64_t *rt_out)
{
    struct cpu_usage_snapshot snap;
    uint64_t base_busy, base_idle;

    acc_phase_reset();

    if (kernel_thread_on_cpu(acc_worker, 0, target) < 0) {
        serial_printk("[selftest] accounting: %s spawn target=%u FAIL\n",
                      tag, target);
        return -1;
    }
    if (acc_wait_ge(&acc_worker_ready, 1) != 0) {
        acc_phase_abort();
        serial_printk("[selftest] accounting: %s ready_timeout target=%u FAIL\n",
                      tag, target);
        return -1;
    }
    if (__atomic_load_n(&acc_worker_cpu, __ATOMIC_ACQUIRE) != target) {
        acc_phase_abort();
        serial_printk("[selftest] accounting: %s pin_violation ran_on=%llu target=%u FAIL\n",
                      tag, (unsigned long long)
                      __atomic_load_n(&acc_worker_cpu, __ATOMIC_ACQUIRE),
                      target);
        return -1;
    }

    /* Baseline AFTER the worker reported ready, so the window below
     * measures only ticks where the worker was the target's workload. */
    if (sched_accounting_read(target, &snap) != 0 || !snap.valid) {
        acc_phase_abort();
        serial_printk("[selftest] accounting: %s baseline target=%u valid=%u FAIL\n",
                      tag, target, (unsigned)snap.valid);
        return -1;
    }
    base_busy = snap.busy_ticks;
    base_idle = snap.idle_ticks;

    /* Busy must accumulate on the target while the worker spins there. */
    uint64_t deadline = jiffies + ACC_DEADLINE_JIFFIES;
    for (;;) {
        if (sched_accounting_read(target, &snap) != 0) {
            acc_phase_abort();
            serial_printk("[selftest] accounting: %s read_fail target=%u FAIL\n",
                          tag, target);
            return -1;
        }
        if (snap.busy_ticks >= base_busy + ACC_BUSY_MIN)
            break;
        if (jiffies >= deadline) {
            acc_phase_abort();
            serial_printk("[selftest] accounting: %s busy_stall target=%u delta=%llu FAIL\n",
                          tag, target,
                          (unsigned long long)(snap.busy_ticks - base_busy));
            return -1;
        }
        arch_cpu_pause();
    }
    /* The worker is the only runnable task on the target: the idle
     * counter must be frozen (small slack tolerates a stray task that
     * briefly landed there). */
    if (snap.idle_ticks > base_idle + ACC_IDLE_SLACK) {
        acc_phase_abort();
        serial_printk("[selftest] accounting: %s idle_advanced target=%u idle_delta=%llu FAIL\n",
                      tag, target,
                      (unsigned long long)(snap.idle_ticks - base_idle));
        return -1;
    }

    __atomic_store_n(&acc_worker_release, 1, __ATOMIC_RELEASE);
    if (acc_wait_ge(&acc_worker_done, 1) != 0) {
        serial_printk("[selftest] accounting: %s done_timeout target=%u FAIL\n",
                      tag, target);
        return -1;
    }

    /* Final deltas for the conservation identity. */
    if (sched_accounting_read(target, &snap) != 0) {
        serial_printk("[selftest] accounting: %s final_read target=%u FAIL\n",
                      tag, target);
        return -1;
    }
    *busy_out = snap.busy_ticks - base_busy;
    *rt_out = __atomic_load_n(&acc_rt_end, __ATOMIC_ACQUIRE) -
              __atomic_load_n(&acc_rt_start, __ATOMIC_ACQUIRE);

    /* The workload left: idle classification must resume on the target
     * (busy was tied to the worker, not stuck on the CPU). */
    deadline = jiffies + ACC_DEADLINE_JIFFIES;
    for (;;) {
        if (sched_accounting_read(target, &snap) != 0) {
            serial_printk("[selftest] accounting: %s resume_read target=%u FAIL\n",
                          tag, target);
            return -1;
        }
        if (snap.idle_ticks - base_idle >= 2)
            break;
        if (jiffies >= deadline) {
            serial_printk("[selftest] accounting: %s idle_resume_stall target=%u FAIL\n",
                          tag, target);
            return -1;
        }
        arch_cpu_pause();
    }
    return 0;
}

/* Simulate an IRQ return with a pending tick while the interrupted
 * task holds a plain lock. Only the unlocked return may consume it. */
static bool check_preempt_return(void)
{
    spinlock_T lock = SPINLOCK_INIT;
    pt_regs_t frame = {0};
    uint64_t flags = arch_local_irq_save();
    percpu_t *cpu = this_cpu();
    uint64_t before = cpu->schedule_count;
    spin_lock(&lock);
    __atomic_store_n(&cpu->need_resched, 1, __ATOMIC_RELEASE);
    context_run_return_work(&frame, CONTEXT_RETURN_FULL);
    bool pending = cpu->schedule_count == before &&
                   __atomic_load_n(&cpu->need_resched, __ATOMIC_ACQUIRE);
    spin_unlock(&lock);
    context_run_return_work(&frame, CONTEXT_RETURN_FULL);
    bool ran = cpu->schedule_count != before;
    arch_local_irq_restore(flags);
    return pending && ran && preempt_count() == 0;
}

int test_sched_accounting(void)
{
    if (!check_preempt_return())
        return -1;
    struct cpu_usage_snapshot snap;
    uint32_t my = cpu_id();
    unsigned t1 = UINT32_MAX, t2 = UINT32_MAX;

    if (num_cpus < 2U) {
        serial_printk("[selftest] accounting: single-cpu skip (num_cpus=%u)\n",
                      (unsigned)num_cpus);
        return 0;
    }

    /* Read API guards: out-of-range CPU and NULL out. */
    if (sched_accounting_read(num_cpus, &snap) != -EINVAL) {
        serial_printk("[selftest] accounting: oor_read_no_einval FAIL\n");
        return -1;
    }
    if (sched_accounting_read(0, (struct cpu_usage_snapshot *)0) != -EINVAL) {
        serial_printk("[selftest] accounting: null_out_no_einval FAIL\n");
        return -1;
    }

    /* Two valid targets other than the runner's CPU. */
    for (unsigned i = 0; i < num_cpus; i++) {
        if (i == my)
            continue;
        if (!__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&percpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE))
            continue;
        if (t1 == UINT32_MAX)
            t1 = i;
        else {
            t2 = i;
            break;
        }
    }
    if (t1 == UINT32_MAX) {
        serial_printk("[selftest] accounting: no_target skip (num_cpus=%u)\n",
                      (unsigned)num_cpus);
        return 0;
    }

    uint64_t busy1 = 0, rt1 = 0;
    if (acc_phase(t1, "A", &busy1, &rt1) != 0)
        return -1;

    uint64_t busy2 = 0, rt2 = 0;
    int two_targets = (t2 != UINT32_MAX);
    if (two_targets) {
        if (acc_phase(t2, "B", &busy2, &rt2) != 0)
            return -1;
    } else {
        serial_printk("[selftest] accounting: single_target=%u "
                      "(conservation cross-check limited)\n", t1);
    }

    /* Conservation: every tick a worker experienced as non-idle is one
     * busy tick on its target CPU.  Bounds absorb the store-vs-snapshot
     * skew and a small amount of stray busy; gross misattribution
     * (busy landing on the wrong CPU, runtime not counted) breaks one. */
    uint64_t busy_total = busy1 + busy2;
    uint64_t rt_total = rt1 + rt2;
    uint64_t stray_ok = ACC_STRAY_BASE + busy_total / 8;
    if (busy_total > rt_total && busy_total - rt_total > stray_ok) {
        serial_printk("[selftest] accounting: busy_leaks rt=%llu busy=%llu FAIL\n",
                      (unsigned long long)rt_total,
                      (unsigned long long)busy_total);
        return -1;
    }
    if (rt_total > busy_total && rt_total - busy_total > ACC_SKEW_SLACK) {
        serial_printk("[selftest] accounting: runtime_unattributed rt=%llu busy=%llu FAIL\n",
                      (unsigned long long)rt_total,
                      (unsigned long long)busy_total);
        return -1;
    }

    /* Epoch idempotency: re-publishing the same parameters must not
     * move the epoch nor reset the counters (worker gone from t1). */
    if (sched_accounting_read(t1, &snap) != 0 || !snap.valid) {
        serial_printk("[selftest] accounting: epoch_presnap target=%u FAIL\n",
                      t1);
        return -1;
    }
    uint64_t pre_busy = snap.busy_ticks;
    uint64_t pre_idle = snap.idle_ticks;
    uint64_t pre_epoch = snap.epoch;
    sched_accounting_cpu_start(t1, snap.tick_hz, true);
    if (sched_accounting_read(t1, &snap) != 0 ||
        snap.epoch != pre_epoch ||
        snap.busy_ticks < pre_busy || snap.idle_ticks < pre_idle) {
        serial_printk("[selftest] accounting: epoch_moved pre=%llu post=%llu FAIL\n",
                      (unsigned long long)pre_epoch,
                      (unsigned long long)snap.epoch);
        return -1;
    }

    serial_printk("[selftest] accounting: PASS targets=%u%s%u "
                  "busy=%llu+%llu rt=%llu+%llu\n",
                  t1, two_targets ? "/" : "-only", two_targets ? t2 : t1,
                  (unsigned long long)busy1, (unsigned long long)busy2,
                  (unsigned long long)rt1, (unsigned long long)rt2);
    return 0;
}
#endif /* OS01_SELFTEST && !__aarch64__ */

#include <selftest/ktest.h>
#if defined(OS01_SELFTEST) && !defined(__aarch64__)
KTEST_CASE_EX(sched, sched_accounting, KTEST_PHASE_POST_SMP, KTEST_FLAG_X86_ONLY,
              test_sched_accounting);
#endif
