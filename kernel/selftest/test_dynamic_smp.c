/* kernel/selftest/test_dynamic_smp.c — x86_64 dynamic-SMP last-CPU
 * acceptance (remove-nr-cpus P4 Task 12b, spec §4.1 rows 1-3).
 *
 * Registered as a LATE case only when the admitted topology exceeds the
 * historical 8-core gate (num_cpus > 8), so the low-core selftest
 * manifests stay byte-identical.  On the 16/65-core matrices it binds a
 * kernel task to the last admitted CPU (CPU 15 / CPU 64) and records:
 *
 *   1. resched SGI: the REAL vector-0x41 handler ran on that CPU and
 *      the bound task reports its running CPU;
 *   2. TLB shootdown: the initiator selected that CPU, its per-CPU ACK
 *      generation advanced, and the initiator returned after the wait;
 *   3. /proc/stat: the real file interface read to EOF yields exactly
 *      one cpuN: record per CPU with the last record cpu<num_cpus-1>:.
 *
 * Rows are emitted as `[dynamic-smp] ...` lines; the QEMU runner
 * (qemutests/dynamic_smp_test.py) requires them, so boot-only output can
 * never satisfy the suite.
 */
#if defined(OS01_SELFTEST) && defined(__x86_64__)

#include <stdint.h>

#include <arch/cpu.h>
#include <arch/irq.h>
#include <arch/smp.h>
#include <core/printk.h>
#include <intr/ipi.h>
#include <memory/slab.h>
#include <memory/tlb.h>
#include <percpu/percpu.h>
#include <sched/task.h>
#include <selftest/dynamic_smp.h>
#include <selftest/dynamic_smp_evidence.h>
#include <selftest/x86_intr.h>
#include <time/timer.h>

#define DYNAMIC_SMP_DEADLINE_JIFFIES  500u   /* ~5 s at 100 Hz */
#define DYNAMIC_SMP_PROCFS_HDR        128u
#define DYNAMIC_SMP_PROCFS_LINE       128u

static volatile uint64_t dyn_worker_ready;
static volatile uint64_t dyn_worker_release;
static volatile uint64_t dyn_worker_done;
static volatile uint64_t dyn_worker_cpu;
static volatile uint64_t dyn_worker_task_cpu;

static uint64_t dyn_worker(uint64_t arg)
{
    (void)arg;
    __atomic_store_n(&dyn_worker_cpu, cpu_id(), __ATOMIC_RELEASE);
    __atomic_store_n(&dyn_worker_task_cpu, (uint64_t)current->cpu,
                     __ATOMIC_RELEASE);
    __atomic_store_n(&dyn_worker_ready, 1, __ATOMIC_RELEASE);

    uint64_t deadline = jiffies + DYNAMIC_SMP_DEADLINE_JIFFIES;
    while (!__atomic_load_n(&dyn_worker_release, __ATOMIC_ACQUIRE) &&
           jiffies < deadline)
        kthread_yield();

    __atomic_store_n(&dyn_worker_done, 1, __ATOMIC_RELEASE);
    return 0;
}

/* Bounded wait on a monotonic per-CPU receipt/flag; IRQs must be on. */
static int dyn_wait_ge(volatile uint64_t *slot, uint64_t want)
{
    uint64_t deadline = jiffies + DYNAMIC_SMP_DEADLINE_JIFFIES;
    while (__atomic_load_n(slot, __ATOMIC_ACQUIRE) < want) {
        if (jiffies >= deadline)
            return -1;
        arch_cpu_pause();
    }
    return 0;
}

static int dyn_last_cpu_online(uint32_t last)
{
    return __atomic_load_n(&percpu_data[last].online, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&percpu_data[last].ipi_ready, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&percpu_data[last].scheduler_ok, __ATOMIC_ACQUIRE);
}

static int dyn_resched_row(uint32_t cpus, uint32_t last)
{
    __atomic_store_n(&dyn_worker_ready, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dyn_worker_release, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dyn_worker_done, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&dyn_worker_cpu, UINT64_MAX, __ATOMIC_RELEASE);
    __atomic_store_n(&dyn_worker_task_cpu, UINT64_MAX, __ATOMIC_RELEASE);

    int pid = kernel_thread_on_cpu(dyn_worker, 0, last);
    if (pid < 0) {
        serial_printk("[dynamic-smp] resched cpus=%u target=%u spawn_failed=%d FAIL\n",
                      cpus, last, pid);
        return -1;
    }
    if (dyn_wait_ge(&dyn_worker_ready, 1) != 0) {
        serial_printk("[dynamic-smp] resched cpus=%u target=%u ready_timeout=1 FAIL\n",
                      cpus, last);
        __atomic_store_n(&dyn_worker_release, 1, __ATOMIC_RELEASE);
        (void)dyn_wait_ge(&dyn_worker_done, 1);
        return -1;
    }

    uint64_t before = selftest_x86_intr_resched_count(last);
    int rc = 0;
    ipi_send(percpu_data[last].arch_processor_id, IPI_VECTOR_RESCHED);

    uint64_t deadline = jiffies + DYNAMIC_SMP_DEADLINE_JIFFIES;
    while (selftest_x86_intr_resched_count(last) <= before) {
        if (jiffies >= deadline) {
            rc = -1;
            break;
        }
        arch_cpu_pause();
    }

    __atomic_store_n(&dyn_worker_release, 1, __ATOMIC_RELEASE);
    if (dyn_wait_ge(&dyn_worker_done, 1) != 0)
        rc = -1;

    if (rc != 0) {
        serial_printk("[dynamic-smp] resched cpus=%u target=%u handler_timeout=1 FAIL\n",
                      cpus, last);
        return -1;
    }

    uint64_t worker_cpu = __atomic_load_n(&dyn_worker_cpu, __ATOMIC_ACQUIRE);
    uint64_t task_cpu =
        __atomic_load_n(&dyn_worker_task_cpu, __ATOMIC_ACQUIRE);
    if (worker_cpu != last || task_cpu != last) {
        serial_printk("[dynamic-smp] resched cpus=%u target=%u task_cpu=%llu "
                      "wrong_cpu=1 FAIL\n", cpus, last,
                      (unsigned long long)task_cpu);
        return -1;
    }

    serial_printk("[dynamic-smp] resched cpus=%u target=%u handler=1 "
                  "task_cpu=%llu\n", cpus, last,
                  (unsigned long long)task_cpu);
    return 0;
}

static int dyn_tlb_row(uint32_t cpus, uint32_t last)
{
    uint32_t gen_before =
        __atomic_load_n(&percpu_data[last].tlb_ack_gen, __ATOMIC_ACQUIRE);

    /* Production serialized protocol: builds the online+ipi_ready target
     * mask (last included), IPIs every target and returns only after
     * every ACK generation reached its expected value. */
    tlb_shootdown();

    uint32_t gen_after =
        __atomic_load_n(&percpu_data[last].tlb_ack_gen, __ATOMIC_ACQUIRE);
    if (gen_after != (uint32_t)(gen_before + 1u)) {
        serial_printk("[dynamic-smp] tlb cpus=%u target=%u gen_before=%u "
                      "gen_after=%u advanced=0 FAIL\n", cpus, last,
                      gen_before, gen_after);
        return -1;
    }

    serial_printk("[dynamic-smp] tlb cpus=%u target=%u selected=1 "
                  "advanced=1 returned=1\n", cpus, last);
    return 0;
}

static int dyn_procstat_row(uint32_t cpus, uint32_t last)
{
    if ((size_t)cpus > (SIZE_MAX - DYNAMIC_SMP_PROCFS_HDR) /
                          DYNAMIC_SMP_PROCFS_LINE)
        return -1;
    size_t cap = DYNAMIC_SMP_PROCFS_HDR +
                 (size_t)cpus * DYNAMIC_SMP_PROCFS_LINE;
    char *buf = kmalloc(cap);
    if (!buf) {
        serial_printk("[dynamic-smp] procstat cpus=%u alloc_failed=1 FAIL\n",
                      cpus);
        return -1;
    }

    size_t len = 0;
    int rc = dynamic_smp_read_procstat(buf, cap, &len);
    if (rc == 0)
        rc = dynamic_smp_procstat_check(buf, len, cpus);
    kfree(buf);

    if (rc != 0) {
        serial_printk("[dynamic-smp] procstat cpus=%u last=%u invalid=1 "
                      "FAIL\n", cpus, last);
        return -1;
    }

    serial_printk("[dynamic-smp] procstat cpus=%u last=%u lines=%u "
                  "last_line=cpu%u:\n", cpus, last, cpus, last);
    return 0;
}

int test_dynamic_smp_last_cpu(void)
{
    if (num_cpus <= 8)
        return 0;            /* registered only above the 8-core gate */

    uint32_t cpus = num_cpus;
    uint32_t last = cpus - 1u;

    if (!this_cpu()->scheduler_ok) {
        serial_printk("[dynamic-smp] last_cpu cpus=%u scheduler_not_ready=1 FAIL\n",
                      cpus);
        return -1;
    }
    if (!dyn_last_cpu_online(last)) {
        serial_printk("[dynamic-smp] last_cpu cpus=%u target=%u not_ready=1 FAIL\n",
                      cpus, last);
        return -1;
    }

    const struct arch_smp_boot_status *st = arch_smp_last_status();
    uint32_t bit_last =
        (st && cpumask_test(last, &st->online_mask) &&
         dyn_last_cpu_online(last)) ? 1u : 0u;
    uint32_t bit64 =
        (cpus > 64u && st && cpumask_test(64u, &st->online_mask) &&
         dyn_last_cpu_online(64u)) ? 1u : 0u;
    serial_printk("[dynamic-smp] handshake cpus=%u last=%u bit_last=%u bit64=%u\n",
                  cpus, last, bit_last, bit64);

    uint64_t flags = arch_local_irq_save();
    arch_local_irq_enable();

    int rc = dyn_resched_row(cpus, last);
    if (rc == 0)
        rc = dyn_tlb_row(cpus, last);
    if (rc == 0)
        rc = dyn_procstat_row(cpus, last);

    arch_local_irq_restore(flags);
    if (rc == 0)
        serial_printk("[dynamic-smp] last_cpu cpus=%u last=%u PASS\n",
                      cpus, last);
    return rc;
}

#endif /* OS01_SELFTEST && __x86_64__ */

#include <selftest/ktest.h>
#if defined(OS01_SELFTEST) && defined(__x86_64__)
KTEST_CASE_EX(smp, dynamic_smp_last_cpu, KTEST_PHASE_POST_SMP,
              KTEST_FLAG_X86_ONLY | KTEST_FLAG_GT_8CPU,
              test_dynamic_smp_last_cpu);
#endif
