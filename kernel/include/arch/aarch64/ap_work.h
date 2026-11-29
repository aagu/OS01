#ifndef OS01_AARCH64_AP_WORK_H
#define OS01_AARCH64_AP_WORK_H

/* kernel/include/arch/aarch64/ap_work.h — M3 AP work-item protocol
 * (spec §6.2). arch-private: the public IPI surface lives in
 * <intr/ipi.h> / <arch/aarch64/ipi.h>; this header is consumed only by
 * the BSP submit side, the AP idle loop (secondary_idle) and the
 * hosttest.
 *
 * Protocol: one slot per CPU, allocated by ap_work_init(ncpus) before
 * any AP starts (deliberately NOT inside percpu_t — the BSP writes
 * another CPU's slot directly). Submit writes the payload with plain
 * stores, then publishes READY with a release store; the AP consumes
 * with acquire loads, performs the work, publishes DONE (release); the
 * BSP waits on DONE (acquire), validates the seq (stale-DONE guard)
 * and re-arms the slot to IDLE for the next round. seq starts at 1:
 * the AP's "last consumed seq" is zero-initialized at allocation, so a
 * seq of 0 can never alias a live request.
 *
 * Timeout is terminal (spec §6.2): a wait that blows its deadline
 * prints the WORK-TIMEOUT probe line and halts the CPU — the slot is
 * never re-armed after a timeout.
 */

#include <stdint.h>
#include <stdbool.h>
#include <config/limits.h>

enum ap_work_state { AP_WORK_IDLE = 0, AP_WORK_READY, AP_WORK_DONE };
enum ap_work_cmd { WORK_READ64 = 1, WORK_BARRIER = 2 };

/* M3.6 Task 26 extension commands. These are consumed by the weak
 * ap_work_ext_run() hook below — the production ap_work.c body does
 * not know their payloads; only the kernel selftest
 * (kernel/selftest/test_aarch64_page_table_multicore.c) overrides the hook
 * (its §8.2⑤ design note describes the map → unmap stress loop that
 * runs as WORK_PT_MAP items). Unknown commands without an override
 * are ignored exactly like before (state stays READY, seq does not
 * advance).
 *
 * 2026-10-19 phantom-ENOENT investigation (roadmap Parked #2): added
 * WORK_PT_REPLACE_LOOP so §5b can have the AP loop map→replace(atomic
 * RW→RO)→unmap on a scratch leaf while the BSP does the same on an
 * adjacent leaf in the same L3 page.  arg0 = pointer to a
 * `struct mc_loop_args` (BSS kernel VA, identical on every core).
 * The handler loops until iters_done == iters OR stop != 0, then
 * sets ap_done = 1 and returns; the BSP polls ap_done + slot
 * state to wait for completion.
 *
 * 2026-11-06 per-CPU tick accounting (Task 4): added
 * WORK_SCHED_TICK_IDLE and WORK_SCHED_TICK_SEND_SGI.
 * WORK_SCHED_TICK_IDLE asks the TARGET CPU to measure its OWN idle
 * window; the measurement must run in the target's idle context (the
 * accounting classifies a sample of the idle task as idle), which is
 * exactly where the ap_work handler runs.
 * WORK_SCHED_TICK_SEND_SGI asks the AP to send a REAL resched SGI4
 * and a TLB SGI3 to the BSP, so the BSP can be the TARGET of a remote
 * interrupt exchange (the BSP's own idle step never reaches its WFI:
 * the BSP tick requests a reschedule on every tick).
 * The handlers live in the tick selftest TU; the kernel keeps exactly
 * ONE strong ap_work_ext_run() dispatcher. */
enum ap_work_cmd_ext { WORK_PT_MAP = 4, WORK_PT_REPLACE_LOOP = 5,
                        WORK_SCHED_TICK_IDLE = 6,
                        WORK_SCHED_TICK_SEND_SGI = 7 };

/* Weak extension dispatcher (M3.6 Task 26): return true when `cmd`
 * was consumed and *out holds the result; false to leave the item
 * pending (legacy behavior for unknown commands). */
bool ap_work_ext_run(uint32_t cmd, uint64_t arg0, uint64_t arg1,
                     uint64_t *out);

struct ap_work {
    /* Plain field, accessed only through the __atomic builtins. This
     * toolchain's __atomic builtins REJECT _Atomic-qualified pointers
     * (clang 23: "address argument to atomic operation must be a
     * pointer to integer"), and <stdatomic.h> is unavailable in the
     * freestanding build (wchar_t) — the same constraint that keeps
     * percpu_t's ipi_ready/tlb_ack_gen tail plain. */
    uint32_t state;
    uint32_t seq;
    uint32_t cmd;
    uint64_t arg0;
    uint64_t arg1;
    uint64_t out;
};

/* Dynamically allocated work-slot table (P3 remove-nr-cpus §3.3.1):
 * ap_work_init(ncpus) allocates ncpus slots plus the per-CPU
 * last-consumed-seq bookkeeping before the first AP starts.  Indexing
 * keeps the ap_work[cpu] syntax. */
extern struct ap_work *ap_work;

/* Allocate the slot table for the approved CPU count.  Idempotent for
 * the same count; a growth request after a smaller allocation fails
 * closed (-EINVAL).  Returns 0, -EINVAL or -ENOMEM. */
int ap_work_init(uint32_t ncpus);

/* BSP side: publish a work item for `cpu`. seq must be strictly
 * per-CPU increasing and start at 1. */
void ap_work_submit(uint32_t cpu, uint32_t seq, uint32_t cmd,
                    uint64_t arg0, uint64_t arg1);

/* BSP side: wait until the slot reaches DONE (or the deadline in
 * cycles expires → FATAL halt). Returns false on a seq mismatch
 * (stale DONE); on success stores the item's `out` (if requested) and
 * re-arms the slot to IDLE. */
bool ap_work_wait(uint32_t cpu, uint32_t seq, uint64_t *out,
                  uint64_t deadline_cycles);

/* AP side: called from the secondary_idle work loop; consumes at most
 * one READY item whose seq differs from the last consumed one. */
void ap_work_run_one(uint32_t cpu);

#endif /* OS01_AARCH64_AP_WORK_H */
