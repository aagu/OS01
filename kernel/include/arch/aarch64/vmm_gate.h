#include <arch/aarch64/vmm_backend.h>
#ifndef OS01_AARCH64_VMM_GATE_H
#define OS01_AARCH64_VMM_GATE_H

/* AArch64 VMM change-entry gate + shootdown foundations (M3 Task 7).
 *
 * Four primitives, all defined in kernel/arch/aarch64/memory/vmm_gate.c:
 *
 *   - Root registry: aarch64_pt_root_publish / aarch64_pt_root_is_published.
 *     Every translation root that is (or was) installed into TTBR must be
 *     published BEFORE install; later shootdown backends (Task 16+) use
 *     is_published to decide whether a root still needs the IPI protocol.
 *     Starts as the AARCH64_PT_EARLY_ROOTS static table, grows via
 *     aarch64_pt_registry_init(num_cpus); idempotent, root_pa==0 rejected,
 *     overflow is a violation.
 *
 *   - smp_starting_enter: one-way latch set by the BSP when AP bring-up
 *     starts. Once set, the pre-SMP grace period in vmm_gate_check is over.
 *
 *   - ipi_ready_publish_and_count: BSP and APs all publish through this
 *     single function (one-shot per CPU, counted in ipi_ready_count).
 *
 *   - vmm_gate_check: entry gate for every arch_vmm_* / aarch64_pt_*
 *     public primitive. Before SMP starts it is a no-op (pre-SMP例外);
 *     after smp_starting_enter it panics unless every CPU discovered from
 *     the DTB has published ipi_ready — a VMM change must never race a
 *     half-started SMP system.
 *
 * Invariant violations reach the weak hook vmm_gate_violation() (default:
 * spin forever — kpanic is not in the aarch64 kernel source whitelist;
 * hosttests override the hook).
 */

#include <stdint.h>
#include <stdbool.h>
#include <config/limits.h>

/* Early inline registry capacity (remove-nr-cpus §3.3.2): the registry
 * starts as this static table — big enough for the pre-`num_cpus`
 * publication window (arch_boot_direct_map_init publishes the M1 root
 * before DTB parsing).  aarch64_pt_registry_init(num_cpus) later
 * swaps in a dynamically allocated table of 2 * num_cpus + 8 slots,
 * copying every early-published root under the lock. */
#define AARCH64_PT_EARLY_ROOTS 16

/* Publish `root_pa` as an installed/installable translation root.
 * Idempotent (re-publishing the same PA returns true); root_pa == 0
 * returns false; a full registry is a violation (and returns false). */
bool aarch64_pt_root_publish(uint64_t root_pa);

/* Grow the published-root registry to hold 2 * ncpus + 8 roots,
 * copying every root published into the early table under
 * published_roots_lock.  Reuses the current table when its capacity
 * already suffices.  Called once after num_cpus is published and the
 * kernel heap is ready, before any AP starts.  Returns 0, -EINVAL
 * (ncpus == 0 or the count would overflow) or -ENOMEM. */
int aarch64_pt_registry_init(uint32_t ncpus);

/* Current registry capacity (slots), for diagnostics and tests. */
uint32_t aarch64_pt_registry_capacity(void);

/* Revoke a published root.  Used for roots private to the BSP: the
 * caller has already restored the kernel TTBR0 and flushed the local
 * TLB.  Runtime interface (the M4 user-task switch path uses it). */
void aarch64_pt_root_unpublish_local(uint64_t root_pa);

/* Refcounted root publication for formal user mm roots shared across
 * multiple CPUs (cross-core IPI mm quiesce).  acquire() increments the
 * active CPU reference count if root_pa is already present (or inserts
 * it with refs=1); release() decrements refs and clears the slot only
 * when the final holder detaches. */
bool aarch64_pt_root_acquire(uint64_t root_pa);
void aarch64_pt_root_release(uint64_t root_pa);

#if AARCH64_EL0_TEST
bool aarch64_vmm_pre_smp(void);
#endif

/* True iff *root is a published root PA. *root == 0 → false. */
bool aarch64_pt_root_is_published(const uint64_t *root);

/* Per-root-page atomic metadata word layout (stored in PMM subpage_pool
 * slot 0 page_meta[slot], accessed lock-free via __atomic_*):
 *   bit 31:    A64_ROOT_OWNED — root is owned by a live formal user mm_t
 *   bits 30:0: active publication/CPU refcount (0..A64_ROOT_REF_MASK) */
#define A64_ROOT_OWNED    (1u << 31)
#define A64_ROOT_REF_MASK 0x7FFFFFFFu

/* The number of roots currently published in the registry (pool-backed
 * O(1) roots plus early/non-pool fallback roots).
 * Under concurrent pool-backed publish/release transitions the pool
 * counter is lock-free and eventually consistent (exact at quiescent
 * points such as selftest/acceptance checks). */
unsigned aarch64_pt_published_root_count(void);

/* O(1) user-mm root ownership and TOCTOU-free teardown helpers backed by
 * PMM 4K page_meta. */
bool aarch64_pt_root_mark_owned(uint64_t root_pa);
bool aarch64_pt_root_is_owned(uint64_t root_pa);
int  aarch64_pt_root_try_begin_destroy(uint64_t root_pa);
void aarch64_pt_root_abort_destroy(uint64_t root_pa);

/* One-way latch: SMP bring-up has started. A second call is a violation. */
void smp_starting_enter(void);

/* One-shot per-CPU ipi_ready publication + global counter increment.
 * BSP and APs call the same function; a second call for the same CPU is
 * a violation. */
void ipi_ready_publish_and_count(uint32_t cpu);

/* Acquire-load the global ipi_ready counter (M3.5 Task 25 shootdown probe).
 * Counted via ipi_ready_publish_and_count(); the BSP starts at 1 once it
 * publishes its own ipi_ready after arch_local_irq_enable() (Task 11 Step 2
 * ordering) and APs add themselves from secondary_idle (Task 10 Step 4).
 * Returns 0 before any CPU has published. The probe waits for this to
 * reach dtb_cpu_count() — counting the BSP itself — before starting work. */
uint32_t ipi_ready_count_get(void);

/* Entry gate for arch_vmm_* / aarch64_pt_* public primitives. */
void vmm_gate_check(void);

/* User-mm runtime gate (aarch64_user_mm_* and the user-root branch
 * of the four 4 KiB arch_vmm_* entries). Returns 0 when a user-mm
 * operation may proceed, -EAGAIN when SMP bring-up has not started,
 * not all DTB target IPIs are ready, or the current CPU is not yet
 * online/ipi_ready/scheduler_ok (except BSP during the boot-5 creation
 * window), and -EOPNOTSUPP when the topology/caller CPU is invalid. */
int aarch64_user_mm_runtime_check(void);

#include <lib/cpumask.h>

/* Pick a target CPU and ready-CPU affinity mask for a new user process:
 * - During BSP boot-5 creation window, returns 0 and sets CPU 0 in allowed_cpus.
 * - At runtime, captures one ready snapshot (online && ipi_ready &&
 *   scheduler_ok), round-robins across it, and writes that snapshot to
 *   allowed_cpus.
 * - On failure, frees/zeroes allowed_cpus (when non-NULL) and returns
 *   a negative errno. */
int aarch64_user_pick_cpu(cpumask_t *allowed_cpus);

/* Weak violation hook (see file comment); defined in vmm_gate.c. */
void vmm_gate_violation(const char *reason);

#endif /* OS01_AARCH64_VMM_GATE_H */
