#include <sched/internal.h>
#include <arch/sched.h>      // AP cooperative scheduling facade (P1)
#include <arch/cpu.h>
#include <arch/irq.h>
#include <arch/spinlock.h>
#include <memory/slab.h>     // P3: sched_balance_init kzalloc
#include <errno.h>
#include <stdint.h>
#include <core/debug.h>
#include <log/log.h>
#include <kernel.h>
#ifdef AARCH64_USER_RUNTIME_TEST
#include <selftest/aarch64_user_runtime.h>
#endif

#if defined(__aarch64__) || defined(SCHED_AARCH64_MIGRATION_HOST)
bool aarch64_vm_task_editing(const struct task_struct *task);
#endif

/* ── sched_balance_init: per-CPU candidate buffers (P3 §3.3.1) ──
 * Each running CPU gets its own preallocated candidate array of
 * `ncpus` entries, so sched_balance() performs zero heap allocation
 * and its stack footprint is independent of the CPU count.  The
 * buffers publish via release stores; the per-CPU balance_active
 * flag protects a CPU already inside a balance pass.
 *
 * The per-buffer entry count (stride) is fixed by the first —
 * boot-time — call; a later request for a larger stride fails closed
 * (-EINVAL).  CPUs whose buffer is missing (e.g. after a host-fixture
 * reset) are (re)provisioned idempotently; the boot path calls this
 * once, before any AP starts. */
static uint32_t balance_buf_capacity;

int sched_balance_init(uint32_t ncpus)
{
    if (ncpus == 0)
        return -EINVAL;
    if (balance_buf_capacity == 0) {
        if ((size_t)ncpus * (size_t)ncpus >
            SIZE_MAX / sizeof(struct sched_balance_cand))
            return -EINVAL;
        /* Publish the stride FIRST: a sched_balance() that races ahead
         * sees capacity != 0 with a NULL buffer and fails safe
         * (balance early), never a stale buffer. */
        __atomic_store_n(&balance_buf_capacity, ncpus, __ATOMIC_RELEASE);
    } else if (ncpus > balance_buf_capacity) {
        return -EINVAL;
    }

    for (uint32_t i = 0; i < ncpus; i++) {
        if (__atomic_load_n(&percpu_data[i].balance_cands, __ATOMIC_ACQUIRE))
            continue;   /* already provisioned */
        struct sched_balance_cand *cands =
            kzalloc((size_t)balance_buf_capacity * sizeof(*cands));
        if (!cands) {
            /* The unprovisioned CPUs simply never balance (sched_balance
             * fails safe on a NULL buffer); the boot caller treats the
             * -ENOMEM as fatal before any AP starts. */
            return -ENOMEM;
        }
        __atomic_store_n(&percpu_data[i].balance_cands, cands,
                         __ATOMIC_RELEASE);
    }
    return 0;
}

/* ── sched_pick_cpu_mask: choose any cpu in @allowed ────
 * Thermal plan Task 2: back-compat callers (do_fork / spawn_user_task)
 * get the all-cpus wrapper below; this entry point is what future
 * pinned service paths consume.  Returns a cpu 0 ≤ c < num_cpus that
 * is (a) online AND scheduler_ok AND (b) has its bit set in @allowed.
 * Returns num_cpus if no such cpu exists or @allowed is empty.
 *
 * Tiebreak: the cpu with the smaller nr_running wins; ties break on
 * cpu_id (deterministic for test assertions).  Complexity O(num_cpus),
 * acceptable for the approved topology.
 */
static unsigned sched_pick_cpu_internal(const cpumask_t *allowed, bool allow_all)
{
    if (!allow_all && (!allowed || !allowed->bits || cpumask_empty(allowed)))
        return num_cpus;
    unsigned best = num_cpus;
    uint32_t min_nr = UINT32_MAX;
    uint32_t me = cpu_id();
    for (uint32_t i = 0; i < num_cpus; i++) {
        if (!allow_all && !cpumask_test(i, allowed))
            continue;
        if (!__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&percpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE))
            continue;
        uint32_t nr = __atomic_load_n(&percpu_data[i].nr_running, __ATOMIC_RELAXED);
        /* Tiebreak: lower nr wins; equal nr prefers the caller's CPU
         * to keep the schedule local; further equal prefers lower i. */
        if (nr < min_nr ||
            (nr == min_nr && (best == num_cpus || i == me))) {
            min_nr = nr;
            best = i;
        }
    }
    return best;
}

unsigned sched_pick_cpu_mask(const cpumask_t *allowed)
{
    return sched_pick_cpu_internal(allowed, false);
}

uint32_t sched_pick_cpu(void)
{
    unsigned c = sched_pick_cpu_internal(NULL, true);
    if (c >= num_cpus)
        c = 0;   /* fallback: BSP, never NULL */
    return (uint32_t)c;
}

/* ── sched_notify_remote: wake remote CPU after enqueue ──
 * Admission-validates the target, publishes need_resched=1 with a
 * release store (readers acquire-load it), then hands off to the arch
 * notification backend (<arch/sched.h>): x86 sends the resched IPI,
 * aarch64 is the P1 polling no-op.
 *
 * An out-of-topology or not-ready target is refused with a logged
 * diagnostic and NOTHING is published: callers (the constructor,
 * fork/exec) admission-validate before publication, so a refused
 * notification is either a bug or a target that will poll/see the
 * work when it becomes ready.
 *
 * If the x86 ipi_send() times out (10K ICR poll), the IPI is silently
 * dropped; need_resched=1 remains the fallback the remote CPU picks
 * up on its next timer tick (≤10 ms) or idle poll.
 */
void sched_notify_remote_cpu(unsigned cpu)
{
    if (cpu >= num_cpus) {
        log_err("[sched] sched_notify_remote: invalid target cpu=%u\n", cpu);
        return;
    }
    if ((int)cpu == (int)cpu_id())
        return;
    percpu_t *dst = &percpu_data[cpu];
    if (!__atomic_load_n(&dst->online, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&dst->scheduler_ok, __ATOMIC_ACQUIRE)) {
        log_err("[sched] sched_notify_remote: target cpu=%u not ready "
                "(online=%u scheduler_ok=%u)\n",
                cpu,
                __atomic_load_n(&dst->online, __ATOMIC_ACQUIRE),
                __atomic_load_n(&dst->scheduler_ok, __ATOMIC_ACQUIRE));
        return;
    }
    /* Publish BEFORE the backend fires: the remote reader acquire-loads
     * need_resched, so the release store orders it ahead of the IPI /
     * polling discovery. */
    __atomic_store_n(&dst->need_resched, 1, __ATOMIC_RELEASE);
    arch_sched_notify_remote(cpu);
}

/* Back-compatible task wrapper for fork/exec publication callers.
 * The kernel-thread constructor uses the value form above because a
 * self-reaping child may outlive its task object immediately at unlock.
 * The lockless cpu read pairs with the rq_lock-protected release
 * stores (task_wake / schedule pick / balance migration). */
void sched_notify_remote(task_t *tsk)
{
    sched_notify_remote_cpu((unsigned)__atomic_load_n(&tsk->cpu,
                                                      __ATOMIC_ACQUIRE));
}

/* ── sched_balance: pull work from busiest CPU ─────────────
 * Called by schedule() when local runqueue has fewer tasks
 * than the busiest CPU.
 *
 * Algorithm:
 *   1. Find busiest CPU (max nr_running, tiebreak max min_vruntime)
 *   2. Gate: proceed if local is idle OR gap >= 2 tasks
 *   3. Steal count = max(1, (src - local) / 2) from rbtree tail
 *   4. Double-lock rq_locks (address-ordered), single IRQ save
 *   5. For each task: dequeue from src, normalize vruntime, enqueue to local
 *   6. If src now empty: src.min_vruntime = 0
 *
 * Takes from the tail (largest deadline) — tasks that just used
 * their slice and won't be scheduled again soon.  Preserves source
 * CPU's hot-cache "about to run" tasks.
 */
#if defined(__aarch64__) || defined(SCHED_AARCH64_MIGRATION_HOST)
static bool aarch64_rq_ready_locked(const percpu_t *rq)
{
    return __atomic_load_n(&rq->online, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&rq->ipi_ready, __ATOMIC_ACQUIRE) &&
           __atomic_load_n(&rq->scheduler_ok, __ATOMIC_ACQUIRE);
}

static bool pull_aarch64_user_task(percpu_t *dst, percpu_t *src)
{
    if (!dst || !src || dst == src)
        return false;

    spinlock_T *lo, *hi;
    if ((uintptr_t)&src->rq_lock < (uintptr_t)&dst->rq_lock) {
        lo = &src->rq_lock;
        hi = &dst->rq_lock;
    } else {
        lo = &dst->rq_lock;
        hi = &src->rq_lock;
    }

    uint64_t flags = arch_local_irq_save();
    spin_lock(lo);
    if (lo != hi)
        spin_lock(hi);

    bool moved = false;
    if (!aarch64_rq_ready_locked(dst) || !aarch64_rq_ready_locked(src))
        goto out_unlock;

    uint32_t dst_nr = __atomic_load_n(&dst->nr_running, __ATOMIC_RELAXED);
    uint32_t src_nr = __atomic_load_n(&src->nr_running, __ATOMIC_RELAXED);
    if (src_nr == 0)
        goto out_unlock;
    if (dst_nr > 0 && src_nr <= dst_nr + 1)
        goto out_unlock;

    int64_t init_pid = __atomic_load_n(&user_init_pid, __ATOMIC_ACQUIRE);
    rbtree_node_t *node = rbtree_last(&src->run_queue);
    while (node) {
        task_t *t = container_of(node, task_t, rb_node);
        rbtree_node_t *prev = rbtree_prev(node);

        if (t != src->idle &&
            t->pid != 1 &&
            t->pid != init_pid &&
            (t->flags & PF_PROCESS) != 0 &&
            t->state == TASK_RUNNING &&
            t->on_rq &&
            __atomic_load_n(&t->cpu, __ATOMIC_RELAXED) == src->cpu_id &&
            cpumask_test(dst->cpu_id, &t->allowed_cpus) &&
            !__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) &&
            t->irq_return_migratable &&
            !aarch64_vm_task_editing(t)) {
#ifdef AARCH64_USER_RUNTIME_TEST
            if (aarch64_user_runtime_test_migration_veto(t)) {
                node = prev;
                continue;
            }
#endif
            dequeue_task(t, src);
            __atomic_store_n(&t->cpu, dst->cpu_id, __ATOMIC_RELEASE);
            uint64_t dst_floor = __atomic_load_n(&dst->min_vruntime,
                                                 __ATOMIC_RELAXED);
            if (t->vruntime < dst_floor)
                t->vruntime = dst_floor;
            enqueue_task(t, dst);
#ifdef AARCH64_USER_RUNTIME_CASE_MIGRATION
            aarch64_user_mig_note_commit(t, src->cpu_id, dst->cpu_id);
#endif
            moved = true;
            break;
        }
        node = prev;
    }

out_unlock:
    spin_unlock(hi);
    if (lo != hi)
        spin_unlock(lo);
    arch_local_irq_restore(flags);
    return moved;
}

void sched_balance(percpu_t *rq)
{
    if (!rq || num_cpus < 2)
        return;
    if (!aarch64_rq_ready_locked(rq))
        return;

    /* P3 §3.3.1: the candidate buffer is preallocated per running CPU
     * by sched_balance_init() — zero heap allocation here, and the
     * stack footprint is independent of the CPU count.  The reentry
     * guard fails safe (balance early) when a same-core caller is
     * already inside a pass. */
    uint32_t stride = __atomic_load_n(&balance_buf_capacity, __ATOMIC_ACQUIRE);
    struct sched_balance_cand *cands =
        __atomic_load_n(&rq->balance_cands, __ATOMIC_ACQUIRE);
#ifdef BALANCE_DEBUG_TRACE
    extern void balance_debug_trace(const char *fmt, ...);
    balance_debug_trace("sb rq=%u num=%u stride=%u cands=%p active=%u rdy=%u/%u/%u lnr=%u\n",
                        rq->cpu_id, num_cpus, stride, (void *)cands,
                        rq->balance_active,
                        rq->online, rq->ipi_ready, rq->scheduler_ok,
                        rq->nr_running);
#endif
    if (!cands || rq->cpu_id >= stride)
        return;
    if (__atomic_exchange_n(&rq->balance_active, 1, __ATOMIC_ACQ_REL))
        return;   /* same-core reentry: the outer pass owns the buffer */

    uint32_t local_nr = __atomic_load_n(&rq->nr_running, __ATOMIC_RELAXED);

    uint32_t count = 0;

    uint32_t ncpus = num_cpus < stride ? num_cpus : stride;
    for (uint32_t i = 0; i < ncpus; i++) {
        if (i == rq->cpu_id || !aarch64_rq_ready_locked(&percpu_data[i]))
            continue;
        uint32_t nr = __atomic_load_n(&percpu_data[i].nr_running,
                                      __ATOMIC_RELAXED);
        if (nr == 0)
            continue;
        if (local_nr > 0 && nr <= local_nr + 1)
            continue;
        cands[count].cpu = i;
        cands[count].nr = nr;
        count++;
    }

    for (uint32_t i = 1; i < count; i++) {
        uint32_t key_cpu = cands[i].cpu;
        uint32_t key_nr = cands[i].nr;
        uint32_t j = i;
        while (j > 0 && (cands[j - 1].nr < key_nr ||
                         (cands[j - 1].nr == key_nr &&
                          cands[j - 1].cpu > key_cpu))) {
            cands[j] = cands[j - 1];
            j--;
        }
        cands[j].cpu = key_cpu;
        cands[j].nr = key_nr;
    }

    for (uint32_t i = 0; i < count; i++) {
        if (pull_aarch64_user_task(rq, &percpu_data[cands[i].cpu]))
            break;
    }

    __atomic_store_n(&rq->balance_active, 0, __ATOMIC_RELEASE);
}
#else
void sched_balance(percpu_t *rq)
{
    /* 1. Find busiest online CPU.  Spec §7: a candidate must be online
     * AND scheduler_ok — an online-but-not-scheduling AP must never be
     * stolen from or balanced against (aarch64 APs stay scheduler_ok=0
     * this phase; x86 APs publish scheduler_ok in their init path). */
    int src_idx = -1;
    uint32_t max_nr = 0;
    uint64_t max_vr = 0;

    for (uint32_t i = 0; i < num_cpus; i++) {
        if (i == rq->cpu_id ||
            !__atomic_load_n(&percpu_data[i].online, __ATOMIC_ACQUIRE) ||
            !__atomic_load_n(&percpu_data[i].scheduler_ok, __ATOMIC_ACQUIRE))
            continue;
        uint32_t nr = __atomic_load_n(&percpu_data[i].nr_running,
                                      __ATOMIC_RELAXED);
        if (nr == 0)
            continue;
        uint64_t vr = __atomic_load_n(&percpu_data[i].min_vruntime,
                                      __ATOMIC_RELAXED);
        if (nr > max_nr || (nr == max_nr && vr > max_vr)) {
            max_nr = nr;
            max_vr = vr;
            src_idx = (int)i;
        }
    }
    if (src_idx < 0)
        return;

    /* 2. Gate */
    if (rq->nr_running > 0) {
        /* Non-idle: require >= 2 task gap to prevent oscillation */
        if (max_nr <= rq->nr_running + 1)
            return;
    }
    /* rq->nr_running == 0: idle steal — unconditional */

    /* 3. Determine steal count */
    int count = (int)(max_nr - rq->nr_running) / 2;
    if (count < 1) count = 1;

    percpu_t *src_rq = &percpu_data[src_idx];

    /* 4. Double-lock, address-ordered, single IRQ save */
    spinlock_T *lo, *hi;
    if ((uintptr_t)&src_rq->rq_lock < (uintptr_t)&rq->rq_lock) {
        lo = &src_rq->rq_lock; hi = &rq->rq_lock;
    } else {
        lo = &rq->rq_lock; hi = &src_rq->rq_lock;
    }

    uint64_t flags = arch_local_irq_save();
    spin_lock(lo);
    if (lo != hi) spin_lock(hi);

    /* 5. Steal from tail */
    int64_t init_pid = __atomic_load_n(&user_init_pid, __ATOMIC_ACQUIRE);
    rbtree_node_t *node = rbtree_last(&src_rq->run_queue);
    int taken = 0;

    while (node && taken < count) {
        task_t *t = container_of(node, task_t, rb_node);

        /* Advance BEFORE erase (rbtree_erase invalidates node's
         * parent/left/right pointers used by rbtree_prev) */
        rbtree_node_t *prev = rbtree_prev(node);

        if (t != src_rq->idle) {
            /* Never migrate the user-space init process (pid==1),
             * and NEVER migrate a task that is on a CPU (running or
             * committed by pick).  schedule() re-enqueues current
             * (on_rq=true) while it still runs (on_cpu=1) for
             * vruntime reordering; without the on_cpu check another
             * CPU's balancer steals it and BOTH CPUs operate on the
             * same task (double-book -> stack clobber, RIP=2/1).
             *
             * Thermal plan Task 2: also refuse to migrate a task
             * across its allowed_cpus mask.  A pinned kernel service
             * (mask == (1<<cpu)) MUST stay on its cpu even if the
             * load-balancer's view would prefer to move it; the
             * plan explicitly forbids the silent fallback.
             */
            if (t->pid != init_pid &&
                !__atomic_load_n(&t->on_cpu, __ATOMIC_ACQUIRE) &&
                cpumask_test(rq->cpu_id, &t->allowed_cpus)) {
                dequeue_task(t, src_rq);
                /* Release store: lockless readers (task_wake's target
                 * capture, sched_notify_remote) pair with it. */
                __atomic_store_n(&t->cpu, rq->cpu_id, __ATOMIC_RELEASE);

                /* Normalize vruntime to target CPU's timeline */
                if (t->vruntime < rq->min_vruntime)
                    t->vruntime = rq->min_vruntime;

                enqueue_task(t, rq);
                taken++;
            }
        }
        node = prev;
    }

    /* 6. Reset min_vruntime if source is now empty */
    if (src_rq->nr_running == 0)
        src_rq->min_vruntime = 0;

    spin_unlock(hi);
    if (lo != hi) spin_unlock(lo);
    arch_local_irq_restore(flags);

    if (taken > 0) {
        debug_sched("balance: CPU%u <- %d tasks from CPU%d (src_nr=%u local_nr=%u)\n",
                    rq->cpu_id, taken, src_idx, src_rq->nr_running, rq->nr_running);
    }
}
#endif
