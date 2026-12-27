#ifndef KERNEL_SCHED_INTERNAL_H
#define KERNEL_SCHED_INTERNAL_H

#include <sched/task.h>
#include <percpu/percpu.h>

/* ── Global/core state access ── */
extern task_t *user_init_task;
extern int64_t  user_init_pid;
pid_t alloc_pid(void);
/* Common process exit teardown and orphan/waitable publication tail. */
_Noreturn void sched_process_exit(uint64_t status);
_Noreturn void sched_process_exit_single(uint64_t status);
bool sched_task_parent_waitable_locked(const task_t *self, const task_t *parent);
void sched_notify_wait_parent_locked(task_t *parent);
void sched_notify_stop_parent_locked(task_t *parent);
void sched_reparent_children_locked(task_t *self, list_t *reap_head);

/* ── EEVDF algorithm constants & interface (fair.c) ── */
#define EEVDF_MIN_SLICE  10   // time slice = 10 ticks = 100ms
#define EEVDF_LATENCY    40   // eligibility window = 40 ticks = 400ms

void update_curr(task_t *task);
int cmp_deadline(rbtree_node_t *a, rbtree_node_t *b);
void enqueue_task(task_t *task, percpu_t *rq);
void dequeue_task(task_t *task, percpu_t *rq);
task_t *pick_eevdf(percpu_t *rq);

/* ── Load balance & CPU placement (balance.c) ── */
void sched_balance(percpu_t *rq);
uint32_t sched_pick_cpu(void);
/* P3 (remove-nr-cpus §3.3.1): preallocate each running CPU's load-
 * balance candidate buffer (ncpus entries per CPU) before any AP
 * starts.  One-shot: a later, larger request fails closed.  Returns
 * 0, -EINVAL or -ENOMEM. */
int sched_balance_init(uint32_t ncpus);
/* Mask-aware picker (thermal plan Task 2): returns a cpu
 * 0 ≤ cpu < num_cpus that is online, scheduler_ok, and whose
 * bit is set in @allowed.  Returns num_cpus when no such cpu
 * exists.  Internally power-of-cap-aware (prefers fewer bits
 * beyond num_cpus so a mask wider than the live set still
 * finds a target).  Old sched_pick_cpu is the all-cpus wrapper
 * for back-compat. */
int sched_init_bsp_cpumask(uint32_t ncpus);
unsigned sched_pick_cpu_mask(const cpumask_t *allowed);
void sched_notify_remote(task_t *tsk);

/* ── Internal helper (exec.c / fork.c shared) ── */
void *fpu_area_alloc(void);
__attribute__((noreturn)) void sched_idle_loop(void);

/* ── Common switch tail (kthread.c; aarch64 EL1 scheduler spec §8.3) ── */
/* Runs on the *next* task's stack, after the architecture has installed
 * next's context. Captures the self-reap decision and the objects to
 * release BEFORE task_finish_switch() clears on_cpu, because after that
 * a waiter may free prev. Never reads prev after task_finish_switch()
 * returns. The single-argument signature is frozen in the series index:
 * on next's stack `current` identifies next, so the self-switch case
 * (actual_prev == current) returns without finish or free. */
void task_switch_complete(task_t *actual_prev);

/* ── PF_SELF_REAP stack-reclaim counter (kthread.c) ─────────────
 * Number of kernel stacks reclaimed through the PF_SELF_REAP path
 * (task_switch_complete()).
 *
 * This is a per-path EVENT counter, deliberately NOT a slab-occupancy
 * reading: a kthread stack is sizeof(union task_union)+STACK_SIZE
 * (64 KiB), the same size a user-space task union, so the 64 KiB slab
 * cache is shared.  A concurrent user-space exec/fork during a
 * measurement window therefore moves any global "objects in use"
 * number, and a leak check built on that number reports a phantom
 * "leaked stack" for a reclaim that actually happened.  Counting the
 * reclaims of THIS path is immune to unrelated allocations and still
 * detects a real leak (a stack that is never freed never bumps the
 * counter). */
uint64_t sched_self_reap_stack_count(void);

/* Notify a destination CPU without retaining a task pointer across
 * publication unlock/reclamation. */
void sched_notify_remote_cpu(unsigned cpu);

/* ── Common kernel-thread constructor (kthread.c) ───────────────────
 * Allocates, initialises and publishes a PF_KTHREAD task.
 *
 * Publication ordering is part of the contract: every fallible step
 * happens BEFORE the task becomes visible to another CPU, and the
 * publication order is task_list_lock then rq_lock.
 *
 * target_cpu: the CPU the task is published on.
 * pinned:     true  -> the task is pinned to target_cpu and its
 *                       allowed_cpus mask is exactly that CPU.
 *             false -> the task may use the default affinity mask.
 *
 * out_task receives the non-owning task pointer, out_pid the PID.
 * Both are captured BEFORE publication; a caller must not dereference
 * out_task after the task has self-reaped. */
int kthread_alloc_and_publish(uint64_t (*fn)(uint64_t), uint64_t arg,
                               const char *name, unsigned target_cpu,
                               bool pinned, task_t **out_task, int *out_pid);

/* ── Generic task publisher (kthread.c) ───────────────────────────
 * The shared half of the kernel-thread constructor: allocate the task
 * union and the thread context, initialise the identity, let the
 * caller attach the architecture resources through `prepare`, then
 * publish under task_list_lock -> rq_lock.
 *
 * prepare(tsk, arg): attach the task's architecture resources.  It
 *   runs after the identity exists and BEFORE the task becomes visible
 *   to another CPU.  A non-zero return aborts the publication and the
 *   hook owns the cleanup of whatever it already acquired.
 * commit(tsk, arg): optional final commit hook.  It runs ONLY after
 *   the locked eligibility re-check passes, under task_list_lock and
 *   the destination rq_lock, right before list insertion.  It must
 *   not fail, allocate, block, or trigger cross-CPU waits.
 * discard(tsk, arg): undo what prepare attached.  It runs ONLY when
 *   prepare succeeded but the locked eligibility re-check refused the
 *   publication.
 *
 * flags carries the task flags (PF_KTHREAD for a kernel thread,
 * PF_PROCESS for a real user task).  Only the kernel-thread path can
 * reach the boot-phase CPU0 fallback: it requires an unpinned task,
 * and a user task is always pinned to its CPU.
 *
 * out_task receives the non-owning task pointer, out_pid the PID.
 * Both are captured BEFORE publication; a caller must not dereference
 * out_task after the task has self-reaped. */
int sched_alloc_and_publish_task(unsigned cpu, const cpumask_t *allowed_cpus,
                                  uint64_t flags, const char *name,
                                  int (*prepare)(task_t *, void *),
                                  void (*commit)(task_t *, void *),
                                  void (*discard)(task_t *, void *),
                                  void *arg,
                                  task_t **out_task, int *out_pid);

/* ── Shared self-reap exit tail (kthread.c) ───────────────────────
 * Records the exit status, detaches the task from the global task
 * list, marks it PF_SELF_REAP + TASK_ZOMBIE and switches out
 * permanently.  The next task's switch tail releases the thread
 * context and the kernel stack.
 *
 * The caller is responsible for whatever must happen BEFORE the task
 * leaves the list (kernel threads release their copied file table
 * here; a user task releases its address space here).  This function
 * never returns. */
_Noreturn void task_exit_self_reap(uint64_t status);

/* ── Kernel-thread exit path (kthread.c) ──────────────────────────
 * Terminates a kernel thread: releases the thread's copied file-table
 * reference, removes it from the global task list, marks it
 * PF_SELF_REAP + TASK_ZOMBIE, and switches away permanently.  The
 * shared init_mm is NOT touched: no VMA is freed and no page table is
 * destroyed (spec §8.3).
 *
 * Only kernel threads may call this; the idle task and user tasks are
 * rejected. */
void kthread_exit(uint64_t code);

/* Release slab-backed kernel resources (thread, fpu_save, stack_alloc_base)
 * of a detached zombie task after its on_cpu has cleared. */
void sched_free_reaped_task(task_t *child);

/* Atomically publish process exit under task_list_lock -> rq_lock:
 * reparent surviving children to registered user_init_task (or BSP idle
 * when none is registered, collecting off-CPU orphan zombies onto reap_head
 * and marking on-CPU orphan zombies PF_SELF_REAP), notify init when it adopts
 * an already off-CPU zombie, then mark self TASK_ZOMBIE (and PF_SELF_REAP +
 * detached if no waitable parent remains). */
void task_publish_process_exit(task_t *self, uint64_t status, list_t *reap_head);

#endif /* KERNEL_SCHED_INTERNAL_H */
