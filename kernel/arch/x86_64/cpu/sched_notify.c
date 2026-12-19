/* x86_64 scheduling-policy backends (<arch/sched.h>, P1 spec §4).
 *
 * The x86 contract keeps the default mask's num_cpus reach and the
 * LAPIC resched IPI addressed by arch_processor_id.  Blocker scanning
 * is centralized on the BSP: when many vCPUs share few host cores,
 * every-CPU scans contend on the global task_list_lock in schedule()
 * and stall fork/wake progress.  The BSP still scans every task,
 * including AP waiters, and wakes them through task_wake()'s remote
 * resched notification.  APs may still call blocker_wait().
 */
#include <arch/sched.h>
#include <percpu/percpu.h>
#include <intr/ipi.h>

void arch_kthread_default_mask(cpumask_t *out)
{
    cpumask_set_all(out);
}

void arch_sched_notify_remote(unsigned cpu)
{
    /* The logical CPU was validated by sched_notify_remote_cpu();
     * the hardware wants the APIC ID, not the logical index. */
    ipi_send(percpu_data[cpu].arch_processor_id, IPI_VECTOR_RESCHED);
}

bool arch_sched_scan_blockers(void)
{
    return cpu_id() == 0;
}

bool arch_task_migratable(const struct task_struct *task)
{
    (void)task;
    return true;
}
