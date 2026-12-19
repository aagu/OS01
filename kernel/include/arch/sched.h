#ifndef KERNEL_ARCH_SCHED_H
#define KERNEL_ARCH_SCHED_H

/* Arch-neutral scheduling-policy facade (aarch64 AP cooperative
 * scheduler P1, spec §4).
 *
 * Common scheduler code includes ONLY this header — never a per-arch
 * path — so the AP cooperation policy stays arch-neutral.  Each
 * architecture provides the three strong backends below in
 * kernel/arch/<arch>/cpu/sched_notify.c.
 */

#ifndef __ASSEMBLER__
#include <stdint.h>
#include <stdbool.h>
#include <lib/cpumask.h>

struct task_struct;

/* Default affinity mask for an UNPINNED kernel thread.
 *
 *   x86_64:  every CPU up to num_cpus (the historical reach; unchanged).
 *   aarch64: CPU0 only — ordinary kernel threads stay on CPU0;
 *            explicit kernel_thread_on_cpu() targets carry their own
 *            single-bit mask (spec §4).
 */
void arch_kthread_default_mask(cpumask_t *out);

/* Remote reschedule notification backend.  Called by
 * sched_notify_remote_cpu() AFTER need_resched was published with a
 * release store, and only for a validated remote target.
 *
 *   x86_64:  ipi_send(arch_processor_id, IPI_VECTOR_RESCHED).
 *   aarch64: P1 polling no-op — AP idles poll their runqueue and
 *            need_resched every iteration (the "polling contract");
 *            P2 replaces this with the resched SGI send.
 */
void arch_sched_notify_remote(unsigned cpu);

/* Whether THIS cpu may scan the global blocker list in schedule().
 * This gates ONLY the scan: any CPU may still install blockers through
 * blocker_wait(); the BSP scanner discovers local and remote waiters
 * and wakes them with task_wake()'s remote notification.
 *
 *   x86_64:  cpu_id() == 0 — BSP-only, so the scan's global
 *            task_list_lock is not contended by every vCPU.
 *   aarch64: cpu_id() == 0 — BSP-only (P2 keeps the single scanner and
 *            the SGI wakeup protocol).
 */
bool arch_sched_scan_blockers(void);

/* Whether an off-CPU runnable user task is currently safe for the
 * arch-neutral load balancer to migrate to another CPU.
 *
 *   x86_64:  always true.
 *   aarch64: false while a user VM transaction is actively editing the
 *            task's address space (!aarch64_vm_task_editing(task)).
 */
bool arch_task_migratable(const struct task_struct *task);
#endif

#endif /* KERNEL_ARCH_SCHED_H */
