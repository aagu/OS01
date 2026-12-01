/* kernel/sched/kthread.c — arch-neutral kernel-thread mechanics
 * (aarch64 EL1 kernel-thread scheduler, Phase 2).
 *
 * This TU owns:
 *   - the common kernel-thread constructor kthread_alloc_and_publish()
 *   - the public kernel-thread entry points kernel_thread(),
 *     kernel_thread_on_cpu() and create_kthread()
 *   - the kernel-thread exit path kthread_exit()
 *   - the common switch tail task_switch_complete() (Phase 1)
 *
 * Nothing in here is architecture-specific and nothing in here names
 * a VFS, user-MM or framebuffer symbol: the arch-specific half of a
 * kernel thread's resource set lives behind the arch_kthread_prepare()
 * / arch_kthread_drop_files() hooks (<arch/context.h>).
 */

#include <sched/task.h>
#include <sched/resource.h>
#include <sched/internal.h>
#include <sched/boot.h>
#include <arch/sched.h>
#include <percpu/percpu.h>
#include <arch/spinlock.h>
#include <arch/irq.h>
#include <memory/slab.h>
#include <string.h>
#include <errno.h>
#ifdef OS01_SELFTEST
#include <selftest/fork.h>
#endif
#if defined(OS01_SELFTEST) && defined(__aarch64__)
#include <selftest/aarch64_scheduler.h>
#include <selftest/aarch64_sched_observer.h>
/* Observer release protocol (P1 Task 2): capture the release token,
 * kfree the object, then record the completion by token alone — the
 * observer never sees a dereference after the real free, and a
 * leftover alloc=false call can no longer fake a completion. */
static inline void kthread_observe_free(void *ptr, unsigned kind)
{
    uint64_t token = aarch64_sched_observe_free_begin(ptr, kind);
    kfree(ptr);
    aarch64_sched_observe_free_complete(token);
}
#else
static inline void kthread_observe_free(void *ptr, unsigned kind)
{
    (void)kind;
    kfree(ptr);
}
#endif

/* The task struct lives at the base of the task_union stack region,
 * so the stack reserve above it must still fit the task struct plus a
 * diagnostic margin.  Enforced at compile time: a task struct that
 * outgrows its own stack is a layout bug, not a runtime condition. */
_Static_assert(sizeof(task_t) + 256 <= STACK_SIZE,
               "task_t does not fit in the task_union stack reserve");

/* ── Placement ────────────────────────────────────────────────
 * The default affinity mask is the architecture policy
 * (<arch/sched.h>): x86 keeps the historical num_cpus reach, aarch64
 * pins ordinary kernel threads to CPU0 (P1 spec §4). */

/* Choose the CPU an unpinned kernel thread runs on.
 *
 * Eligible means online && scheduler_ok (sched_pick_cpu_mask()).
 * If no CPU is eligible:
 *   - while the BSP boot creation window is open, fall back to CPU0
 *     (spec §8.1: the x86 boot-phase exception).  This is what lets
 *     net_lwip_init() create the lwIP tcpip thread before the BSP
 *     has published scheduler_ok.
 *   - otherwise there is no valid target: -EINVAL.  A runtime
 *     "no eligible target" is NOT a boot-phase case. */
uint64_t sched_bsp_early_cpumask_word = 1ULL;

int sched_init_bsp_cpumask(uint32_t ncpus)
{
    cpumask_t m = {0};
    int rc = cpumask_alloc_n(&m, ncpus);
    if (rc != 0)
        return rc;
    m.bits[0] = 1ULL;
    uint64_t *old = init_task_union.task.allowed_cpus.bits;
    init_task_union.task.allowed_cpus = m;
    if (old && old != &sched_bsp_early_cpumask_word)
        kfree(old);
    return 0;
}

static int kthread_place_unpinned(unsigned *out_cpu)
{
    cpumask_t mask = {0};
    int rc = cpumask_alloc(&mask);
    if (rc != 0)
        return rc;
    arch_kthread_default_mask(&mask);
    unsigned c = sched_pick_cpu_mask(&mask);
    cpumask_free(&mask);
    if (c >= num_cpus) {
        if (!sched_boot_creation_open())
            return -EINVAL;
        if (!__atomic_load_n(&percpu_data[0].online, __ATOMIC_ACQUIRE))
            return -EINVAL;
        c = 0;
    }
    *out_cpu = c;
    return 0;
}

#ifdef OS01_SELFTEST
static struct {
    uint32_t armed;
    pid_t parent_pid;
    pid_t child_pid;
    enum sched_fork_test_point point;
    unsigned nth;
    unsigned point_seen;
    unsigned hit_count;
    unsigned event_counts[SCHED_FORK_EVENT_COUNT];
    int resource_delta[SCHED_FORK_RES_COUNT];
} g_fork_test;

void sched_fork_test_arm(pid_t parent_pid, enum sched_fork_test_point point, unsigned nth)
{
    __atomic_store_n(&g_fork_test.armed, 0, __ATOMIC_RELEASE);
    g_fork_test.parent_pid = parent_pid;
    g_fork_test.child_pid = 0;
    g_fork_test.point = point;
    g_fork_test.nth = nth;
    g_fork_test.point_seen = 0;
    g_fork_test.hit_count = 0;
    for (unsigned i = 0; i < SCHED_FORK_EVENT_COUNT; i++)
        g_fork_test.event_counts[i] = 0;
    for (unsigned i = 0; i < SCHED_FORK_RES_COUNT; i++)
        g_fork_test.resource_delta[i] = 0;
    __atomic_store_n(&g_fork_test.armed, 1, __ATOMIC_RELEASE);
}

bool sched_fork_test_hit(pid_t parent_pid, enum sched_fork_test_point point)
{
    if (!__atomic_load_n(&g_fork_test.armed, __ATOMIC_ACQUIRE))
        return false;
    if (parent_pid <= 0 || parent_pid != g_fork_test.parent_pid)
        return false;
    if (point == SCHED_FORK_TEST_NONE || point != g_fork_test.point)
        return false;
    unsigned seq = __atomic_add_fetch(&g_fork_test.point_seen, 1, __ATOMIC_RELAXED);
    if (g_fork_test.nth > 0 && seq == g_fork_test.nth) {
        __atomic_add_fetch(&g_fork_test.hit_count, 1, __ATOMIC_RELAXED);
        return true;
    }
    return false;
}

void sched_fork_test_record(pid_t parent_pid, enum sched_fork_test_event event, pid_t child_pid)
{
    if (!__atomic_load_n(&g_fork_test.armed, __ATOMIC_ACQUIRE))
        return;
    if (parent_pid <= 0 || parent_pid != g_fork_test.parent_pid)
        return;
    if ((unsigned)event >= SCHED_FORK_EVENT_COUNT)
        return;
    __atomic_add_fetch(&g_fork_test.event_counts[event], 1, __ATOMIC_RELAXED);
    if (event == SCHED_FORK_EVENT_PID_ALLOCATED && child_pid > 0)
        __atomic_store_n(&g_fork_test.child_pid, child_pid, __ATOMIC_RELAXED);
}

void sched_fork_test_resource_delta(pid_t parent_pid, enum sched_fork_test_resource kind, int delta)
{
    if (!__atomic_load_n(&g_fork_test.armed, __ATOMIC_ACQUIRE))
        return;
    if (parent_pid <= 0 || parent_pid != g_fork_test.parent_pid)
        return;
    if ((unsigned)kind >= SCHED_FORK_RES_COUNT)
        return;
    __atomic_add_fetch(&g_fork_test.resource_delta[kind], delta, __ATOMIC_RELAXED);
}

void sched_fork_test_disarm(struct sched_fork_test_observation *out)
{
    __atomic_store_n(&g_fork_test.armed, 0, __ATOMIC_ACQ_REL);
    if (!out)
        return;
    out->parent_pid = g_fork_test.parent_pid;
    out->child_pid = __atomic_load_n(&g_fork_test.child_pid, __ATOMIC_RELAXED);
    out->point = g_fork_test.point;
    out->nth = g_fork_test.nth;
    out->hit_count = __atomic_load_n(&g_fork_test.hit_count, __ATOMIC_RELAXED);
    for (unsigned i = 0; i < SCHED_FORK_EVENT_COUNT; i++)
        out->event_counts[i] = __atomic_load_n(&g_fork_test.event_counts[i], __ATOMIC_RELAXED);
    for (unsigned i = 0; i < SCHED_FORK_RES_COUNT; i++)
        out->resource_delta[i] = __atomic_load_n(&g_fork_test.resource_delta[i], __ATOMIC_RELAXED);
}
#endif

/* ── The generic task publisher ────────────────────────────────
 * Allocates, initialises and publishes a task.
 *
 * The architecture half of the resource set is delegated to the
 * caller through three hooks:
 *
 *   prepare(tsk, arg)  attach the task's architecture resources.  It
 *                      runs after the identity exists and before the
 *                      task becomes visible to another CPU.  A
 *                      non-zero return aborts the publication and the
 *                      hook owns the cleanup of what it acquired.
 *   commit(tsk, arg)   optional final commit under task_list_lock and
 *                      the destination rq_lock, after the eligibility
 *                      re-check passes and before list insertion.
 *   discard(tsk, arg)  undo what prepare attached.  It runs ONLY when
 *                      prepare succeeded but the locked eligibility
 *                      re-check refused the publication.
 *
 * Order matters and is part of the contract: every fallible step
 * happens BEFORE the task becomes visible to another CPU, and the
 * publication order is task_list_lock then rq_lock.
 */
int sched_alloc_and_publish_task(unsigned cpu, const cpumask_t *allowed_cpus,
                                  uint64_t flags, const char *name,
                                  int (*prepare)(task_t *, void *),
                                  void (*commit)(task_t *, void *),
                                  void (*discard)(task_t *, void *),
                                  void *arg,
                                  task_t **out_task, int *out_pid)
{
#ifdef OS01_SELFTEST
    bool is_fork_publish = (commit != NULL);
    pid_t fork_parent_pid = (is_fork_publish && current) ? current->pid : 0;
#endif
    if (out_task)
        *out_task = NULL;
    if (out_pid)
        *out_pid = 0;

    /* 1. Validate.  Everything before this point is a no-op. */
    if (!prepare || !allowed_cpus || !allowed_cpus->bits)
        return -EINVAL;
    if (cpu >= num_cpus)
        return -EINVAL;
    if (!cpumask_test(cpu, allowed_cpus))
        return -EINVAL;
    if (!__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE))
        return -EINVAL;
    if ((flags & PF_PROCESS) &&
        !__atomic_load_n(&percpu_data[cpu].ipi_ready, __ATOMIC_ACQUIRE))
        return -EINVAL;
    if (!__atomic_load_n(&percpu_data[cpu].scheduler_ok,
                         __ATOMIC_ACQUIRE)) {
        /* The boot-phase exception: while the BSP boot window is open
         * (CPU0 online, scheduler_ok not yet published — the
         * kernel_start_userspace creation window), a task may land on
         * CPU0.  A real user task in this window MUST stay pinned to
         * CPU0 (allowed_cpus == 1ULL).  Once the window is closed no
         * CPU0 fallback exists at all. */
        bool boot_fallback = cpu == 0 && sched_boot_creation_open();
        if (!boot_fallback)
            return -EINVAL;
    }

    /* 2. Allocate the raw task-union space (with alignment slack so
     *    the masked `current` accessor resolves the task) and the
     *    thread context. */
    void *raw = kmalloc(sizeof(union task_union) + STACK_SIZE);
    if (!raw)
        return -ENOMEM;
#ifdef OS01_SELFTEST
    if (is_fork_publish)
        sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_STACK, 1);
#endif
#if defined(OS01_SELFTEST) && defined(__aarch64__)
    aarch64_sched_observe_resource(raw, 1, true);
#endif
    task_t *tsk = (task_t *)(((uint64_t)raw + STACK_SIZE - 1) &
                             ~(uint64_t)(STACK_SIZE - 1));
    /* Keep the task metadata and diagnostic reserve below the usable
     * stack.  Retain this runtime guard alongside the static assertion:
     * it checks the geometry used by this allocation path itself. */
    if (sizeof(task_t) > STACK_SIZE ||
        (size_t)256 > STACK_SIZE - sizeof(task_t)) {
#ifdef OS01_SELFTEST
        if (is_fork_publish)
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_STACK, -1);
#endif
        kthread_observe_free(raw, 1);
        return -EINVAL;
    }
    thread_t *thd = kmalloc(sizeof(thread_t));
    if (!thd) {
#ifdef OS01_SELFTEST
        if (is_fork_publish)
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_STACK, -1);
#endif
        kthread_observe_free(raw, 1);
        return -ENOMEM;
    }
#ifdef OS01_SELFTEST
    if (is_fork_publish)
        sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_THREAD, 1);
#endif
#if defined(OS01_SELFTEST) && defined(__aarch64__)
    aarch64_sched_observe_resource(thd, 2, true);
#endif

    cpumask_t task_mask = {0};
    if (cpumask_alloc(&task_mask) != 0) {
#ifdef OS01_SELFTEST
        if (is_fork_publish) {
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_THREAD, -1);
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_STACK, -1);
        }
#endif
        kthread_observe_free(thd, 2);
        kthread_observe_free(raw, 1);
        return -ENOMEM;
    }
#ifdef OS01_SELFTEST
    if (is_fork_publish)
        sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_MASK, 1);
#endif
    cpumask_copy(&task_mask, allowed_cpus);

    /* 3. Zero the new task and its thread context. */
    memset(tsk, 0, sizeof(task_t));
    memset(thd, 0, sizeof(thread_t));
    tsk->thread = thd;
    tsk->stack_alloc_base = raw;

    /* 4. Identity, metadata and affinity. */
    task_identity_init(tsk, name);
    itimer_task_init(tsk);
    task_nofile_init(tsk);
    tsk->pid        = alloc_pid();
#ifdef OS01_SELFTEST
    if (is_fork_publish)
        sched_fork_test_record(fork_parent_pid, SCHED_FORK_EVENT_PID_ALLOCATED, tsk->pid);
#endif
    tsk->parent     = current;
    tsk->pgrp       = current->pgrp;
    tsk->session    = current->session;
    tsk->ctty_type  = current->ctty_type;
    tsk->ctty       = current->ctty;
    tsk->addr_limit = current->addr_limit;
    tsk->priority   = 3;
    tsk->signal     = 0;
    tsk->blocked    = current->blocked;
    tsk->exit_code  = 0;
    tsk->cpu        = cpu;

    /* Signal handlers are value-copied from the parent (the kernel
     * thread inherits the parent's handler table, like every other
     * task creation path). */
    for (int sig = 0; sig < NSIG; sig++)
        tsk->sighand[sig] = current->sighand[sig];

    /* Fresh blocker / wait / io nodes: a kernel thread starts with no
     * blocker and with empty wait and io lists. */
    list_init(&tsk->list);
    list_init(&tsk->wait_list);
    list_init(&tsk->io_wait_node);
    tsk->blocker.type = BLOCKER_NONE;
    tsk->blocker.check = NULL;
    tsk->blocker.signal_can_wake = false;

    /* EEVDF fair start: the new task joins the target CPU's timeline
     * no later than its current task, so a fresh kernel thread cannot
     * run ahead of the task that created it. */
    uint64_t fair_start = __atomic_load_n(&percpu_data[cpu].min_vruntime,
                                          __ATOMIC_RELAXED);
    tsk->vruntime = current->vruntime < fair_start ? current->vruntime
                                                   : fair_start;
    tsk->deadline = tsk->vruntime + EEVDF_MIN_SLICE;

    /* Affinity: caller-supplied explicit mask (validated above to contain
     * the initial CPU), copied into task-owned storage. */
    tsk->allowed_cpus = task_mask;

    /* 5. Flags: exactly what the caller asked for.  PF_SELF_REAP and
     *    the on-CPU / on-runqueue / in-schedule flags are never
     *    inherited. */
    tsk->flags = flags;

    /* 6. Architecture resources: the inherited mm/CR3, the copied file
     *    table, the FPU save area and the first-entry frame.  The hook
     *    cleans up and NULLs whatever it acquired when it fails, so
     *    the common rollback only has to free the thread struct and the
     *    raw stack. */
    int rc = prepare(tsk, arg);
    if (rc) {
#ifdef OS01_SELFTEST
        if (is_fork_publish) {
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_MASK, -1);
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_THREAD, -1);
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_STACK, -1);
        }
#endif
        cpumask_free(&tsk->allowed_cpus);
        kthread_observe_free(thd, 2);
        kthread_observe_free(raw, 1);
        return rc;
    }

    /* 7. Publish atomically.  task_list_lock is taken first and the
     *    destination runqueue lock second; both are released in reverse
     *    order.  No fallible operation follows insertion. */
    percpu_t *rq = &percpu_data[cpu];
    uint64_t tl_flags = spin_lock_irqsave(&task_list_lock);
    uint64_t rq_flags = spin_lock_irqsave(&rq->rq_lock);

    /* Re-validate the placement under the same protected snapshot that
     * publishes the task: the target CPU must still be usable. */
    bool cpu0_only = cpumask_test(0, allowed_cpus) &&
                     cpumask_next(0, allowed_cpus) >= num_cpus;
    bool boot_fallback = cpu == 0 && sched_boot_creation_open() &&
                         (!(flags & PF_PROCESS) || cpu0_only);
    bool inject_reject = false;
#ifdef OS01_SELFTEST
    if (is_fork_publish &&
        sched_fork_test_hit(fork_parent_pid, SCHED_FORK_TEST_PUBLISH_B))
        inject_reject = true;
#endif
    if (inject_reject ||
        !__atomic_load_n(&rq->online, __ATOMIC_ACQUIRE) ||
        ((flags & PF_PROCESS) &&
         !__atomic_load_n(&rq->ipi_ready, __ATOMIC_ACQUIRE)) ||
        (!__atomic_load_n(&rq->scheduler_ok, __ATOMIC_ACQUIRE) &&
         !boot_fallback)) {
        spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
        spin_unlock_irqrestore(&task_list_lock, tl_flags);
        /* The prepare hook acquired its resources before the locked
         * re-check; unwind them in reverse order when that re-check
         * rejects the publication. */
        if (discard)
            discard(tsk, arg);
#ifdef OS01_SELFTEST
        if (is_fork_publish) {
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_MASK, -1);
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_THREAD, -1);
            sched_fork_test_resource_delta(fork_parent_pid, SCHED_FORK_RES_TASK_STACK, -1);
        }
#endif
        cpumask_free(&tsk->allowed_cpus);
        kthread_observe_free(thd, 2);
        kthread_observe_free(raw, 1);
        return -EINVAL;
    }

    if (commit) {
#ifdef OS01_SELFTEST
        sched_fork_test_record(fork_parent_pid, SCHED_FORK_EVENT_COMMIT, tsk->pid);
#endif
        commit(tsk, arg);
    }

    /* The comm protocol (spec §8.1 / monitor spec §5.1): a NAMED
     * create_kthread published its name before publication (written by
     * task_identity_init above); a plain kernel_thread inherits its
     * creator's comm under task_list_lock — the same lock the procfs
     * snapshot copy uses, so a reader never sees a half-written comm. */
    if (!name)
        task_comm_inherit(tsk, current);

    /* Capture the outputs BEFORE the task becomes visible: a caller
     * never has to look the task up again, and no failure path after
     * this point exists (nothing fallible follows). */
    if (out_task)
        *out_task = tsk;
    if (out_pid)
        *out_pid = (int)tsk->pid;

#ifdef OS01_SELFTEST
    if (is_fork_publish)
        sched_fork_test_record(fork_parent_pid, SCHED_FORK_EVENT_LIST_INSERT, tsk->pid);
#endif
    list_add_to_before(&init_task_union.task.list, &tsk->list);
    tsk->state = TASK_RUNNING;
#ifdef OS01_SELFTEST
    if (is_fork_publish)
        sched_fork_test_record(fork_parent_pid, SCHED_FORK_EVENT_RQ_ENQUEUE, tsk->pid);
#endif
    enqueue_task(tsk, rq);

    spin_unlock_irqrestore(&rq->rq_lock, rq_flags);
    spin_unlock_irqrestore(&task_list_lock, tl_flags);

    /* cpu is a value captured before publication. A newly visible
     * self-reaping task may be reclaimed as soon as the locks drop. */
    sched_notify_remote_cpu(cpu);
    return 0;
}

/* ── The kernel-thread flavour of the publisher ─────────────────
 * A kernel thread owns the shared init_mm, a copied file table and an
 * FPU save area; the arch hook acquires them and builds the first-entry
 * context.  The hook owns the cleanup of whatever it acquired, so the
 * failure path above only has to release the thread struct and the raw
 * stack. */

struct kthread_prepare_ctx {
    uint64_t (*fn)(uint64_t);
    uint64_t arg;
};

static int kthread_prepare(task_t *tsk, void *arg)
{
    struct kthread_prepare_ctx *ctx = arg;
    int rc = arch_kthread_prepare(tsk, ctx->fn, ctx->arg);
    if (rc)
        return rc;
#if defined(OS01_SELFTEST) && defined(__aarch64__)
    /* FPU ledger leg, alloc side.  The arch layer owns whether a save
     * area exists (x86 allocates one in arch_kthread_prepare; aarch64
     * currently produces NULL).  Observing whatever it produced HERE
     * keeps fpu_live a real allocation observation — a future aarch64
     * FPU allocation flows through the same ledger as stack/thread,
     * paired with the free-side observation in task_switch_complete.
     * observe_resource() ignores NULL, so today's NULL is recorded as
     * "no allocation", not as a hardcoded zero. */
    aarch64_sched_observe_resource(tsk->fpu_save, 3, true);
#endif
    return 0;
}

static void kthread_discard(task_t *tsk, void *arg)
{
    (void)arg;
    /* arch_kthread_prepare acquired FPU after the copied file table;
     * unwind in reverse order. */
    if (tsk->fpu_save) {
        kthread_observe_free(tsk->fpu_save, 3);
        tsk->fpu_save = NULL;
    }
    arch_kthread_drop_files(tsk);
}

int kthread_alloc_and_publish(uint64_t (*fn)(uint64_t), uint64_t arg,
                               const char *name, unsigned target_cpu,
                               bool pinned, task_t **out_task, int *out_pid)
{
    if (out_task)
        *out_task = NULL;
    if (out_pid)
        *out_pid = 0;

    if (!fn)
        return -EINVAL;

    cpumask_t allowed = {0};
    if (cpumask_alloc(&allowed) != 0)
        return -ENOMEM;
    if (pinned)
        cpumask_set(target_cpu, &allowed);
    else
        arch_kthread_default_mask(&allowed);
    struct kthread_prepare_ctx ctx = { .fn = fn, .arg = arg };
    int rc = sched_alloc_and_publish_task(target_cpu, &allowed, PF_KTHREAD, name,
                                          kthread_prepare, NULL, kthread_discard,
                                          &ctx, out_task, out_pid);
    cpumask_free(&allowed);
    return rc;
}

/* ── Public kernel-thread API ─────────────────────────────────
 * The signatures and return conventions are unchanged:
 * kernel_thread() and kernel_thread_on_cpu() return the new PID or a
 * negative errno; create_kthread() returns a non-owning task pointer or
 * NULL. */

/* Create a PF_KTHREAD task that runs fn(arg).
 *
 * flags: only 0 and PF_KTHREAD are accepted call shapes; anything
 * else is -EINVAL.  Both accepted values produce a PF_KTHREAD task. */
int kernel_thread(uint64_t (*fn)(uint64_t), uint64_t arg, uint64_t flags)
{
    if (flags & ~(uint64_t)PF_KTHREAD)
        return -EINVAL;

    unsigned cpu;
    int rc = kthread_place_unpinned(&cpu);
    if (rc)
        return rc;

    task_t *tsk = NULL;
    int pid = 0;
    rc = kthread_alloc_and_publish(fn, arg, NULL, cpu, false, &tsk, &pid);
    if (rc)
        return rc;
    return pid;
}

/* Create a PF_KTHREAD task pinned to one CPU.
 *
 * The CPU must be online and have published scheduler_ok: a pinned
 * kernel service may not start on a half-initialised CPU.  Unlike an
 * unpinned creation, this never gets the boot-phase exception. */
int kernel_thread_on_cpu(uint64_t (*fn)(uint64_t), uint64_t arg, unsigned cpu)
{
    if (cpu >= num_cpus)
        return -EINVAL;
    if (!__atomic_load_n(&percpu_data[cpu].online, __ATOMIC_ACQUIRE) ||
        !__atomic_load_n(&percpu_data[cpu].scheduler_ok, __ATOMIC_ACQUIRE))
        return -EINVAL;

    task_t *tsk = NULL;
    int pid = 0;
    int rc = kthread_alloc_and_publish(fn, arg, NULL, cpu, true, &tsk, &pid);
    if (rc)
        return rc;
    return pid;
}

/* Create a named PF_KTHREAD task.
 *
 * The returned pointer is a non-owning reference: it must not be
 * dereferenced after the task has self-reaped. */
struct task_struct *create_kthread(uint64_t (*fn)(uint64_t), uint64_t arg,
                                   const char *name)
{
    unsigned cpu;
    if (kthread_place_unpinned(&cpu) != 0)
        return NULL;

    task_t *tsk = NULL;
    int pid = 0;
    if (kthread_alloc_and_publish(fn, arg, name, cpu, false, &tsk, &pid) != 0)
        return NULL;
    return tsk;
}

/* Cooperative yield API. schedule() intentionally returns with IRQs
 * masked after a real switch, so preserve and restore the caller's
 * state here.  Distinct from libc sched_yield(), which is not linked
 * as this implementation. */
void kthread_yield(void)
{
    arch_irq_state_t flags = arch_local_irq_save();
    schedule();
    arch_local_irq_restore(flags);
}

/* ── The shared self-reap exit tail ────────────────────────────
 * Record the status, detach from the global task list, mark for
 * self-reclaim and switch out permanently.  The next task's switch
 * tail frees the thread context, the FPU area and the raw stack.
 *
 * Everything that must happen while the task is still a normal list
 * member — a kernel thread's copied file table, a user task's address
 * space — belongs to the caller, BEFORE this tail runs. */
_Noreturn void task_exit_self_reap(uint64_t status)
{
    task_t *self = current;

    self->exit_code = status;

    /* On-CPU: our kernel stack is in use until the switch tail clears
     * on_cpu.  A waiter must not free us after we set ZOMBIE below
     * (the final schedule() still runs on this stack). */
    __atomic_store_n(&self->on_cpu, 1, __ATOMIC_RELEASE);

    /* Remove from the global list and mark for self-reclaim.  The
     * transition is atomic under task_list_lock (IRQs off): a tick
     * firing between any two steps could otherwise re-enqueue a
     * still-RUNNING task whose stack the switch tail is about to
     * free. */
    uint64_t fl = spin_lock_irqsave(&task_list_lock);
    list_del(&self->list);
    self->list.next = NULL;
    self->list.prev = NULL;
    self->flags |= PF_SELF_REAP;
    self->state = TASK_ZOMBIE;
    spin_unlock_irqrestore(&task_list_lock, fl);

    /* Switch out permanently: the switch tail frees the thread
     * context, the FPU area and the raw stack. */
    schedule();

    /* A ZOMBIE task is never re-enqueued, so schedule() always
     * switches away.  If a future early-return path (scheduler_ok ==
     * 0, or in_schedule) ever let us fall through, we are off-list +
     * ZOMBIE + PF_SELF_REAP — halt rather than return into the
     * first-entry trampoline's epilogue, which would exit again and
     * double-list_del our already-NULL'd list node. */
    for (;;)
        arch_cpu_halt();
}

/* ── Kernel-thread exit ───────────────────────────────────────
 * Terminates a kernel thread.  Only kernel threads may call this;
 * the idle task and user tasks are rejected.
 *
 * The shared init_mm is NOT touched: no VMA is freed and no page table
 * is destroyed here (spec §8.3).  The thread's copied file-table
 * reference is released through the arch hook, using the existing pin
 * protocol (detach under task_list_lock, unpin outside it). */
void kthread_exit(uint64_t code)
{
    task_t *self = current;

    if (!self || !(self->flags & PF_KTHREAD) ||
        self == percpu_data[self->cpu].idle) {
        /* Not a kernel thread: refuse.  The idle task must never exit
         * and a user task must go through the user exit path. */
        for (;;)
            arch_cpu_halt();
    }

    /* Release the copied file table (x86) before switching out.  The
     * hook detaches under task_list_lock and unpins outside it. */
    arch_kthread_drop_files(self);

    task_exit_self_reap(code);
}

/* ── PF_SELF_REAP stack-reclaim counter ─────────────────────────
 * Counts the kernel stacks this path reclaimed (see
 * sched_self_reap_stack_count() in <sched/internal.h> for why a
 * per-path counter is used instead of a global slab-occupancy
 * reading).  Bumped from task_switch_complete() on whichever CPU runs
 * the next task's switch tail, hence the atomic. */
static volatile uint64_t g_self_reap_stacks;

uint64_t sched_self_reap_stack_count(void)
{
    return __atomic_load_n(&g_self_reap_stacks, __ATOMIC_ACQUIRE);
}

/* Runs on the *next* task's stack. Captures the objects to release BEFORE
 * task_finish_switch() clears on_cpu and determines self-reap
 * responsibility under lock: after that a waiter may free prev, and
 * reading prev afterwards is a use-after-free. */
void task_switch_complete(task_t *actual_prev)
{
    if (actual_prev == current) return; /* never finish/free our own stack */

    /* Everything prev-owned is captured BEFORE task_finish_switch()
     * clears on_cpu: after that a waiter may free prev and reading it
     * is a use-after-free. */
    thread_t *thd  = actual_prev->thread;
    void      *fpu  = actual_prev->fpu_save;
    void      *stk  = actual_prev->stack_alloc_base;
    uint64_t  *mask_bits = actual_prev->allowed_cpus.bits;

#if defined(OS01_SELFTEST) && defined(__aarch64__)
    uintptr_t live_sp;
    __asm__ __volatile__("mov %0, sp" : "=r"(live_sp));
    bool next_stack = live_sp < (uintptr_t)actual_prev ||
                      live_sp >= (uintptr_t)actual_prev + STACK_SIZE;
    aarch64_sched_observe_reap(actual_prev, next_stack);
#endif

    bool self_reap = task_finish_switch(actual_prev);

    if (self_reap) {
#if defined(OS01_SELFTEST) && defined(__aarch64__)
        uint64_t thd_tok = thd ? aarch64_sched_observe_free_begin(thd, 2) : 0;
        uint64_t fpu_tok = fpu ? aarch64_sched_observe_free_begin(fpu, 3) : 0;
        uint64_t stk_tok = stk ? aarch64_sched_observe_free_begin(stk, 1) : 0;
#endif
        if (thd) {
            kfree(thd);
#if defined(OS01_SELFTEST) && defined(__aarch64__)
            aarch64_sched_observe_free_complete(thd_tok);
#endif
        }
        if (fpu) {
            kfree(fpu);
#if defined(OS01_SELFTEST) && defined(__aarch64__)
            aarch64_sched_observe_free_complete(fpu_tok);
#endif
        }
        if (mask_bits && mask_bits != &sched_bsp_early_cpumask_word) {
            kfree(mask_bits);
        }
        if (stk) {
            kfree(stk);
            __atomic_add_fetch(&g_self_reap_stacks, 1, __ATOMIC_ACQ_REL);
#if defined(OS01_SELFTEST) && defined(__aarch64__)
            aarch64_sched_observe_free_complete(stk_tok);
#endif
        }
    }
}

void sched_free_reaped_task(task_t *child)
{
    if (!child)
        return;
    if (child->allowed_cpus.bits &&
        child->allowed_cpus.bits != &sched_bsp_early_cpumask_word) {
        cpumask_free(&child->allowed_cpus);
    } else {
        child->allowed_cpus.bits = NULL;
    }
    if (child->thread)
        kthread_observe_free(child->thread, 2);
    if (child->fpu_save)
        kthread_observe_free(child->fpu_save, 3);
    if (child->stack_alloc_base)
        kthread_observe_free(child->stack_alloc_base, 1);
}
