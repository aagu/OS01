/* Host-only runtime surface for compiling the REAL
 * kernel/sched/core.c (P2 Task 2: blocker protocol + wake producers).
 * Derived from sched_notify_test_runtime.h (same core.c surface) with
 * the blocker-specific lock/assertion spies added.
 *
 * Pattern follows switch_complete_test_runtime.h: heavyweight kernel
 * headers are skipped via their include guards and a small controlled
 * surface is provided instead, so the fixture drives the PRODUCTION
 * sched_notify_remote_cpu(), the PRODUCTION blocker_wait()/schedule()
 * scan gating and the PRODUCTION arch backends — never a mock of any
 * of them.
 *
 * Two compilation modes:
 *   - PRODUCTION OBJECT (kernel/sched/core.c): this header is the only
 *     preinclude; it skips sched/task.h, sched/internal.h, sched/diag.h,
 *     percpu/percpu.h, memory/slab.h, arch/spinlock.h, arch/irq.h,
 *     arch/cpu.h, core/debug.h, core/panic.h, log/log.h, kernel.h,
 *     core/assert.h and intr/ipi.h via their guards and provides the
 *     surface below.  The REAL <arch/sched.h> facade header is small
 *     and host-safe: it is NOT skipped.
 *   - TEST TU (test_blocker_remote_wake.c):
 *     FRAMEWORK_INC preincludes test_platform.h FIRST (defining
 *     TEST_PLATFORM_H); this header then DEFINES the whole control/spy
 *     layer.  Exactly one test TU is linked per binary.
 *
 * core.c DEFINES init_mm / init_task_union / init_task / task_list_lock /
 * task_list_next / task_list_add / user_init_task / user_init_pid /
 * alloc_pid / task_wake / blocker_wake / blocker_wait /
 * sched_unblock_blocked / task_finish_switch / schedule — the test TU
 * never redefines any of those.
 */
#ifndef BLOCKER_RUNTIME_H
#define BLOCKER_RUNTIME_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <lib/cpumask.h>
#include <errno.h>
#include <string.h>
#include "test_cpu_capacity.h"

/* ── Skip the real kernel headers via their include guards ─────── */
#define KERNEL_TASK_H
#define KERNEL_SCHED_INTERNAL_H
#define KERNEL_SCHED_DIAG_H
#define _KERNEL_PERCPU_H
#define _KERNEL_SLAB_H
#define _ARCH_SPINLOCK_H
#define _ARCH_IRQ_H
#define _ARCH_CPU_H
#define _KERNEL_DEBUG_H
#define _KERNEL_PANIC_H
#define _KERNEL_HANG_H
#define _KERNEL_LOG_H
#define _KERNEL_H
#define _KERNEL_ASSERT_H
#define _KERNEL_IPI_H

#ifndef NSIG
#define SIGHUP    1
#define SIGINT    2
#define SIGQUIT   3
#define SIGILL    4
#define SIGTRAP   5
#define SIGABRT   6
#define SIGBUS    7
#define SIGFPE    8
#define SIGKILL   9
#define SIGUSR1  10
#define SIGSEGV  11
#define SIGUSR2  12
#define SIGPIPE  13
#define SIGALRM  14
#define SIGTERM  15
#define SIGCHLD  17
#define SIGCONT  18
#define SIGSTOP  19
#define SIGTSTP  20
#define SIGTTIN  21
#define SIGTTOU  22
#define SIGURG   23
#define SIGWINCH 28
#define SIGRTMIN_KERNEL 32
#define SIGRTMAX_KERNEL 64
#define NSIG     65
#endif

#include <uapi/time.h>
#ifndef SA_NOCLDSTOP
#define SA_NOCLDSTOP 1
#endif

/* ── Constants the skipped headers normally provide ───────────── */
#include <config/limits.h>
#ifndef STACK_SIZE
#define STACK_SIZE (32 * 1024)
#endif

/* Same values as sched/task.h. */
#define PF_SELF_REAP   (1 << 5)
#define PF_KTHREAD     (1 << 0)
#define PF_PROCESS     (1 << 1)
#define PF_THREAD      (1 << 2)
#define PF_KERNEL_WAIT (1 << 6)
#define TASK_RUNNING       (1 << 0)
#define TASK_INTERRUPTIBLE (1 << 1)
#define TASK_UNINTERRUPTIBLE (1 << 2)
#define TASK_ZOMBIE   (1 << 3)
#define TASK_STOPPED  (1 << 4)
#ifndef WNOHANG
#define WNOHANG    1
#endif
#ifndef WUNTRACED
#define WUNTRACED  4
#endif
#ifndef WCONTINUED
#define WCONTINUED 8
#endif
#define WAIT_STATUS_STOPPED(sig) ((((sig) & 0xff) << 8) | 0x7f)
#define WAIT_STATUS_CONTINUED    0xffff
#define BLOCKER_NONE      0
#define BLOCKER_WAITPID   1
#define BLOCKER_NANOSLEEP 2
#define CTTY_NONE 0
#define CTTY_PHYS 1
#define CTTY_PTY  2

/* Same values as sched/internal.h and core/panic.h. */
#define EEVDF_MIN_SLICE 10
#define EEVDF_LATENCY   40
#define HANG_THRESHOLD  50

/* Same values as intr/ipi.h. */
#define IPI_VECTOR_TLB     0x40
#define IPI_VECTOR_RESCHED 0x41

typedef int pid_t;

/* ── Fixture list (mirrors libc/include/list.h semantics) ─────── */
typedef struct mock_list {
    struct mock_list *next, *prev;
} list_t;

static inline void list_init(list_t *l)
{
    l->next = l;
    l->prev = l;
}

static inline void list_add_to_before(list_t *entry, list_t *new_entry)
{
    new_entry->next = entry;
    new_entry->prev = entry->prev;
    entry->prev->next = new_entry;
    entry->prev = new_entry;
}

static inline void list_del(list_t *entry)
{
    entry->next->prev = entry->prev;
    entry->prev->next = entry->next;
}

/* ── rbtree surface ──────────────────────────────────────────────
 * Default: stubbed (the notify/scan cases never enqueue for real —
 * pick_eevdf/dequeue/enqueue are test spies).
 *
 * BLOCKER_RUNTIME_REAL_FAIR: the REAL red-black tree, so the REAL
 * fair.c can be linked instead of the spies.  This is what the
 * aarch64 schedule-charge regression needs: update_curr() must never
 * be a stub — the assertion is about the real vruntime value. */
#ifdef BLOCKER_RUNTIME_REAL_FAIR
typedef struct rbtree_node {
    struct rbtree_node *left;
    struct rbtree_node *right;
    struct rbtree_node *parent;
    unsigned long color;
} rbtree_node_t;
typedef struct rbtree_root { rbtree_node_t *rb_node; } rbtree_root_t;
static inline int rbtree_empty(rbtree_root_t *root) { return root->rb_node == NULL; }
rbtree_node_t *rbtree_insert(rbtree_root_t *root, rbtree_node_t *node,
                             int (*cmp)(rbtree_node_t *a, rbtree_node_t *b));
void rbtree_erase(rbtree_root_t *root, rbtree_node_t *node);
rbtree_node_t *rbtree_first(rbtree_root_t *root);
rbtree_node_t *rbtree_last(rbtree_root_t *root);
rbtree_node_t *rbtree_prev(rbtree_node_t *node);
rbtree_node_t *rbtree_next(rbtree_node_t *node);
#else
typedef struct { uint64_t stub; } rbtree_node_t;
typedef struct { uint64_t stub; } rbtree_root_t;
void *rbtree_last(rbtree_root_t *root);
void *rbtree_prev(void *node);
void rbtree_erase(rbtree_root_t *root, rbtree_node_t *node);
#endif

/* ── Spin surface ───────────────────────────────────────────────
 * Production objects get the recording copy (mock_record_lock_op is
 * DEFINED in the test TU); the TEST TU's spin functions come from
 * test_platform.h under the same guard. */
#ifndef OS01_HOST_SPINLOCK_T_PROVIDED
#define OS01_HOST_SPINLOCK_T_PROVIDED
typedef struct { unsigned long lock; } spinlock_T;
#ifndef SPINLOCK_INIT
#define SPINLOCK_INIT { .lock = 1UL }
#endif
static inline void raw_spin_init(spinlock_T *l) { l->lock = 1UL; }
static inline _Bool raw_spin_is_locked(const spinlock_T *l) { return __atomic_load_n(&l->lock, __ATOMIC_ACQUIRE) != 1UL; }
static inline _Bool spin_is_locked(const spinlock_T *l) { return raw_spin_is_locked(l); }
void mock_record_lock_op(spinlock_T *l, int is_lock);
uint64_t arch_local_irq_save(void);
void arch_local_irq_restore(uint64_t flags);
static inline void spin_init(spinlock_T *l) { l->lock = 1; }
static inline void spin_lock(spinlock_T *l) { mock_record_lock_op(l, 1); }
static inline void spin_lock_nested(spinlock_T *l, unsigned int subclass) { (void)subclass; spin_lock(l); }
static inline void spin_unlock(spinlock_T *l) { mock_record_lock_op(l, 0); }
static inline uint64_t spin_lock_irqsave(spinlock_T *l) { uint64_t flags=arch_local_irq_save(); mock_record_lock_op(l, 1); return flags; }
static inline void spin_unlock_irqrestore(spinlock_T *l, uint64_t f) { mock_record_lock_op(l, 0); arch_local_irq_restore(f); }
#endif

typedef struct mm_struct {
    spinlock_T lock;
    uint64_t resident_bytes;
} mm_t;

/* ── Fixture thread context / blocker / task_t ──────────────────
 * Field-for-field the names core.c's schedule()/task_wake()/
 * blocker_wait() paths touch, plus everything INIT_TASK initialises. */
typedef struct thread_struct {
    uint64_t sched_flags;
} thread_t;

/* Forward declaration REQUIRED before the callback typedef: a struct
 * tag first named inside a function prototype would create a
 * prototype-scope type incompatible with the file-scope task_t below
 * (the real sched/task.h forward-declares for the same reason). */
struct task_struct;
typedef bool (*blocker_check_t)(struct task_struct *waiter);

typedef struct {
    int type;
    blocker_check_t check;
    bool signal_can_wake;
} blocker_t;

typedef struct blocker_data {
    struct task_struct *waited_child;
    int64_t waited_pid;
} blocker_data_t;

struct thread_group;
typedef struct task_struct {
    list_t list;
    volatile int64_t state;
    uint64_t flags;

    mm_t *mm;
    thread_t *thread;
    uint64_t addr_limit;

    int64_t pid;
    int64_t pgrp;
    int64_t session;
    int64_t counter;
    int64_t signal;
    int64_t blocked;
    uint64_t kq_sig_interest;
    int64_t priority;

    rbtree_node_t rb_node;
    uint64_t vruntime;
    uint64_t deadline;
    uint64_t runtime_ticks;    /* per-task runtime (accounting.c) */
    bool on_rq;
    bool irq_return_migratable;

    char comm[64];
    uint32_t cpu;
    cpumask_t allowed_cpus;

    blocker_t blocker;
    blocker_data_t blocker_data;
    uint64_t birth_id;
    uint64_t utime_ticks;
    uint64_t stime_ticks;

    struct task_struct *parent;
    int64_t exit_code;
    list_t wait_list;
    list_t io_wait_node;

    uint32_t in_schedule;
    uint32_t on_cpu;

    void *ctty;
    int ctty_type;

    struct sigaction sighand[NSIG];
    uint64_t abort_wait_signals;
    int64_t tgid;
    struct thread_group *tg;
    list_t tg_node;
    int *clear_child_tid;
    int      stop_sig;
    uint32_t cont_seq;
    bool     wait_stop_pending;
    bool     wait_cont_pending;
    int      waited_options;
    spinlock_T sigq_lock;
    uint32_t   sigq_seq;
    struct sigqueue_entry {
        uint8_t  used;
        uint8_t  sig;
        int16_t  si_code;
        int32_t  sender_pid;
        uint32_t sender_uid;
        uint32_t seq;
        uint64_t sigval_raw;
    } sigq[32];
    bool     syscall_restart_pending;
    uint64_t syscall_restart_nr;
    uint64_t syscall_restart_arg0;
} task_t;
#define OS01_SIGQUEUE_MAX 32
typedef struct sigqueue_entry sigqueue_entry_t;

typedef union task_union {
    task_t task;
    char stack[STACK_SIZE];
} task_union_t;

extern uint64_t sched_bsp_early_cpumask_word;

/* INIT_TASK: same field set the real sched/task.h macro initialises. */
#define INIT_TASK(task)               \
{                                     \
    .state = TASK_UNINTERRUPTIBLE,    \
    .flags = PF_KTHREAD,              \
    .list = {&(task).list, &(task).list}, \
    .mm = &mock_init_mm,              \
    .thread = &init_thread,           \
    .addr_limit = 0xffff800000000000, \
    .blocked = 0,                     \
    .pid = 0,                         \
    .pgrp = 1,                        \
    .session = 1,                     \
    .counter = 0,                     \
    .signal = 0,                      \
    .priority = 2,                    \
    .ctty_type = CTTY_NONE,           \
    .ctty = NULL,                     \
    .comm = "idle",                   \
    .allowed_cpus = { .bits = &sched_bsp_early_cpumask_word }, \
}

/* ── Mock percpu ────────────────────────────────────────────────
 * Field-for-field the names the production objects touch, including
 * arch_processor_id (the x86 backend's IPI target).  Both modes name
 * the type percpu_t with the SAME layout. */
typedef struct mock_percpu {
    uint32_t cpu_id;
    uint32_t arch_processor_id;
    uint32_t online;
    uint32_t ipi_ready;
    uint32_t scheduler_ok;
    uint64_t need_resched;
    rbtree_root_t run_queue;
    task_t *idle;
    uint64_t schedule_count;
    uint64_t min_vruntime;
    spinlock_T rq_lock;
    uint32_t nr_running;
    uint64_t watchdog_counter;
    /* P3 (remove-nr-cpus): balance.c's per-CPU preallocated candidate
     * buffer + same-core reentry guard (sched_balance_init).  Mirrors
     * kernel/include/percpu/percpu.h's definition. */
    uint32_t cpu_capacity;
    uint32_t cpu_arch_id;
    uint32_t balance_active;
    struct sched_balance_cand *balance_cands;
} mock_percpu_t;

#ifndef OS01_MOCK_SCHED_BALANCE_CAND
#define OS01_MOCK_SCHED_BALANCE_CAND
struct sched_balance_cand { uint32_t cpu; uint32_t nr; uint64_t load; };
#endif

#define percpu_t mock_percpu_t

extern mock_percpu_t percpu_data[TEST_MAX_CPUS];
extern uint32_t num_cpus;
extern uint32_t percpu_table_capacity(void);
extern spinlock_T task_list_lock;
extern task_union_t init_task_union;

static inline task_t *task_find_by_pid_locked(int pid)
{
    list_t *pos = init_task_union.task.list.next;
    while (pos && pos != &init_task_union.task.list) {
        task_t *t = (task_t *)((char *)pos - __builtin_offsetof(task_t, list));
        if ((int)t->pid == pid)
            return t;
        pos = pos->next;
    }
    return NULL;
}

extern mm_t mock_init_mm;
extern thread_t init_thread;
extern task_t *user_init_task;
struct rusage;
int64_t do_waitpid(int64_t pid, int *user_status, int options);
int64_t do_wait4(int64_t pid, int *user_status, int options, struct rusage *user_rusage);
void sched_free_reaped_task(task_t *t);
void sched_notify_stop_parent_locked(task_t *parent);
void sched_reparent_children_locked(task_t *self, list_t *reap_head);
#ifndef debug_task
#define debug_task(...) ((void)0)
#endif
extern int64_t user_init_pid;

/* this_cpu/cpu_id resolve through a repointable fixture pointer.
 * Macro-mapped (not redefined as functions): test_platform.h already
 * defines inert static inlines with those names in the TEST TU, and a
 * macro makes every production call site — including the REAL backend
 * objects — resolve through the fixture. */
extern percpu_t *mock_sched_this_cpu;
static inline percpu_t *mock_sched_this_cpu_ptr(void) { return mock_sched_this_cpu; }
static inline uint32_t mock_sched_cpu_id(void)
{
    return mock_sched_this_cpu ? mock_sched_this_cpu->cpu_id : 0;
}
#define this_cpu() mock_sched_this_cpu_ptr()
#define cpu_id() mock_sched_cpu_id()

/* ── IRQ surface (spies defined in the test TU) ───────────────── */
typedef uint64_t arch_irq_state_t;
arch_irq_state_t arch_local_irq_save(void);
void arch_local_irq_restore(arch_irq_state_t state);
void arch_local_irq_enable(void);

/* idle_task_resume's halt (skipped <arch/cpu.h>); inert on the host. */
static inline void arch_cpu_halt(void) { }

/* ── Production interfaces under test ─────────────────────────── */
void schedule(void);
int blocker_wait(blocker_check_t check, int type, bool signal_can_wake);
void blocker_wake(task_t *task);
void task_list_add(task_t *task);
list_t *task_list_next(list_t *pos);
void sched_unblock_blocked(void);
void task_wake(task_t *t);
bool task_finish_switch(task_t *prev);
void task_publish_process_exit(task_t *self, uint64_t status, list_t *reap_head);
void sched_notify_remote_cpu(unsigned cpu);
void sched_notify_remote(task_t *tsk);
unsigned sched_pick_cpu_mask(const cpumask_t *allowed);
void sched_balance(percpu_t *rq);

/* fair.c stand-ins (NOT linked in this fixture — the spies are the
 * test's observation points; no scheduler algorithm is copied).
 *
 * BLOCKER_RUNTIME_REAL_FAIR: the REAL kernel/sched/fair.c is linked
 * instead, so update_curr() is never stubbed.  The DECLARATIONS stay
 * either way — core.c needs them. */
void update_curr(task_t *task);
void enqueue_task(task_t *task, percpu_t *rq);
void dequeue_task(task_t *task, percpu_t *rq);
task_t *pick_eevdf(percpu_t *rq);

/* Switch plumbing spies. */
void mock_arch_task_switch(task_t *prev, task_t *next);
void arch_task_prepare_first_switch(task_t *t, void (*idle_entry)(void));
void arch_task_check_prev(task_t *t);
#define switch_to(prev, next) mock_arch_task_switch((prev), (next))

/* `current` resolves through a repointable fixture pointer. */
extern task_t *mock_sched_current;
#define current mock_sched_current

/* ── Arch facade hooks (P1 spec §4): declared for both modes; the
 *    common binary's test TU defines controllable spies, the backend
 *    binaries link the REAL per-arch backends. ──────────────────── */
void arch_kthread_default_mask(cpumask_t *out);
void arch_sched_notify_remote(unsigned cpu);
bool arch_sched_scan_blockers(void);

/* x86 IPI surface (spy in the test TU). */
void ipi_send(uint32_t dest_apic_id, uint8_t vector);

/* ── Log surface (counting spies in the test TU) ──────────────── */
void mock_log_err_impl(const char *fmt, ...);
void mock_log_warn_impl(const char *fmt, ...);
void mock_log_info_impl(const char *fmt, ...);
#define log_err(...)  mock_log_err_impl(__VA_ARGS__)
#define log_warn(...) mock_log_warn_impl(__VA_ARGS__)
#define log_info(...) mock_log_info_impl(__VA_ARGS__)
#ifndef OS01_HOST_DEBUG_SCHED
#define OS01_HOST_DEBUG_SCHED
#define debug_sched(...) do { } while (0)
#endif
#define ASSERT(x) do { (void)(x); } while (0)
#define hang_dump_all() mock_hang_dump_all()
void mock_hang_dump_all(void);

#ifndef container_of
#define container_of(ptr, type, member) ({ \
    const typeof( ((type *)0)->member ) *__mptr = (ptr); \
    (type *)( (char *)__mptr - offsetof(type,member) );})
#endif

/* P3 (remove-nr-cpus): balance.c's sched_balance_init() allocates the
 * per-CPU candidate buffers through the slab surface this mock
 * short-circuits; the test TU provides the mock definitions. */
void *kzalloc(size_t size);
size_t kfree(void *address);

#ifdef TEST_PLATFORM_H
/* ══ Test TU: the whole control/spy layer is DEFINED here ════════ */

mock_percpu_t percpu_data[TEST_MAX_CPUS];
uint32_t num_cpus = 1;
/* percpu.c is not linked here; core.c's OOB clamp consults the table
 * capacity, which the fixed mock array provides. */
uint32_t percpu_table_capacity(void) { return TEST_MAX_CPUS; }
mm_t mock_init_mm = { .lock = SPINLOCK_INIT };
thread_t init_thread;
percpu_t *mock_sched_this_cpu;
task_t *mock_sched_current;
uint64_t sched_bsp_early_cpumask_word = 1ULL;
__attribute__((weak)) void *kzalloc(size_t sz) { return calloc(1, sz); }
__attribute__((weak)) size_t kfree(void *p) { free(p); return 0; }

/* ── Lock-order recorder ── */
spinlock_T *mock_lock_log_addr[256];
int mock_lock_log_is_lock[256];
int mock_lock_log_count;
void (*mock_lock_event_hook)(spinlock_T *, int);
void (*mock_enqueue_event_hook)(task_t *);
void mock_record_lock_op(spinlock_T *l, int is_lock)
{
    if (mock_lock_log_count < 256) {
        mock_lock_log_addr[mock_lock_log_count] = l;
        mock_lock_log_is_lock[mock_lock_log_count] = is_lock;
    }
    mock_lock_log_count++;
    if (mock_lock_event_hook) mock_lock_event_hook(l, is_lock);
}

/* ── IRQ spies ── */
void (*mock_irq_mask_hook)(void);
int mock_irq_save_calls, mock_irq_restore_calls, mock_irq_enable_calls;
arch_irq_state_t mock_irq_state;
arch_irq_state_t arch_local_irq_save(void)
{
    mock_irq_save_calls++;
    arch_irq_state_t old = mock_irq_state;
    mock_irq_state = 1;
    if (mock_irq_mask_hook) mock_irq_mask_hook();
    return old;
}
void arch_local_irq_restore(arch_irq_state_t state)
{
    mock_irq_restore_calls++;
    mock_irq_state = state;
}
void arch_local_irq_enable(void) { mock_irq_enable_calls++; mock_irq_state = 0; }

/* ── Log counters ── */
int mock_log_err_calls, mock_log_warn_calls, mock_log_info_calls;
void mock_log_err_impl(const char *fmt, ...)  { (void)fmt; mock_log_err_calls++; }
void mock_log_warn_impl(const char *fmt, ...) { (void)fmt; mock_log_warn_calls++; }
void mock_log_info_impl(const char *fmt, ...) { (void)fmt; mock_log_info_calls++; }
void mock_hang_dump_all(void) { }

/* ── Switch plumbing spies ── */
int mock_switch_calls;
task_t *mock_switch_prev, *mock_switch_next;
void (*mock_switch_hook)(task_t *prev, task_t *next);
void mock_arch_task_switch(task_t *prev, task_t *next)
{
    mock_switch_calls++;
    mock_switch_prev = prev;
    mock_switch_next = next;
    if (mock_switch_hook) {
        void (*h)(task_t *, task_t *) = mock_switch_hook;
        mock_switch_hook = NULL;
        h(prev, next);
    }
}
void arch_task_prepare_first_switch(task_t *t, void (*idle_entry)(void))
{
    (void)t;
    (void)idle_entry;
}
void arch_task_check_prev(task_t *t) { (void)t; }

/* ── fair.c stand-in spies ──────────────────────────────────────
 * BLOCKER_RUNTIME_REAL_FAIR: the REAL fair.c is linked, so these
 * spies are NOT emitted (a duplicate definition would collide). */
#ifndef BLOCKER_RUNTIME_REAL_FAIR
int mock_update_curr_calls;
void update_curr(task_t *task) { (void)task; mock_update_curr_calls++; }

int mock_enqueue_calls;
task_t *mock_enqueue_last;
percpu_t *mock_enqueue_rq;
void enqueue_task(task_t *task, percpu_t *rq)
{
    if (mock_enqueue_event_hook) mock_enqueue_event_hook(task);
    mock_enqueue_calls++;
    mock_enqueue_last = task;
    mock_enqueue_rq = rq;
    task->on_rq = true;
    rq->nr_running++;
}
int mock_dequeue_calls;
void dequeue_task(task_t *task, percpu_t *rq)
{
    mock_dequeue_calls++;
    (void)task;
    (void)rq;
    if (rq->nr_running > 0)
        rq->nr_running--;
}
task_t *mock_pick_next;   /* NULL = idle */
task_t *mock_idle_task;
task_t *pick_eevdf(percpu_t *rq)
{
    (void)rq;
    return mock_pick_next ? mock_pick_next : mock_idle_task;
}
#endif /* !BLOCKER_RUNTIME_REAL_FAIR */

/* ── rbtree stubs (balance.c's migration path stays unreachable:
 *    every fixture nr_running is 0, so rbtree_last is never hit) ── */
#ifndef BLOCKER_RUNTIME_REAL_FAIR
void *rbtree_last(rbtree_root_t *root) { (void)root; return NULL; }
void *rbtree_prev(void *node) { (void)node; return NULL; }
void rbtree_erase(rbtree_root_t *root, rbtree_node_t *node)
{
    (void)root;
    (void)node;
}
#endif

/* ── x86 IPI spy ── */
int mock_ipi_send_calls;
uint32_t mock_ipi_dest_apic_id;
uint8_t mock_ipi_vector;
uint64_t mock_ipi_need_resched_at_send;   /* dst need_resched at call time */
void ipi_send(uint32_t dest_apic_id, uint8_t vector)
{
    mock_ipi_send_calls++;
    mock_ipi_dest_apic_id = dest_apic_id;
    mock_ipi_vector = vector;
}

/* ── Arch facade-hook spies (common binary only; the backend binaries
 *    link the REAL backends and must NOT define these) ──────────── */
#ifdef BLOCKER_TEST_SPIES
int mock_arch_notify_calls;
unsigned mock_arch_notified_cpu;
uint64_t mock_arch_notify_need_at_hook;
int mock_scan_blockers_calls;
int mock_arch_scan_blockers;   /* <0: derive from cpu_id()==0 */
void arch_sched_notify_remote(unsigned cpu)
{
    mock_arch_notify_calls++;
    mock_arch_notified_cpu = cpu;
    if (cpu < TEST_MAX_CPUS)
        mock_arch_notify_need_at_hook = percpu_data[cpu].need_resched;
}
bool arch_sched_scan_blockers(void)
{
    mock_scan_blockers_calls++;
    if (mock_arch_scan_blockers >= 0)
        return mock_arch_scan_blockers != 0;
    return cpu_id() == 0;
}
#endif /* BLOCKER_TEST_SPIES */

/* ── Blocker spy surface (test TU only) ───────────────────────────
 * The lock-order recorder (mock_record_lock_op) is augmented with a
 * per-call depth snapshot so the production callbacks can assert the
 * frozen lock state: a callback runs UNDER task_list_lock and never
 * under an rq_lock; schedule() runs under neither. */
int mock_lock_depth_at_callback;
task_t *mock_cb_task;
int mock_cb_calls;
int mock_sched_lock_ops_at_call;

/* ── Reset (test TU: links core.c) ── */
#ifdef BLOCKER_TEST_SPIES
void sched_notify_reset(void)
{
    memset(percpu_data, 0, sizeof(percpu_data));
    for (uint32_t i = 0; i < TEST_MAX_CPUS; i++) {
        percpu_data[i].cpu_id = i;
        percpu_data[i].arch_processor_id = i;
        spin_init(&percpu_data[i].rq_lock);
    }
    num_cpus = 1;
    mock_sched_this_cpu = &percpu_data[0];
    mock_irq_mask_hook = NULL;
    mock_lock_event_hook = NULL;
    mock_enqueue_event_hook = NULL;
    mock_lock_log_count = 0;
    memset(mock_lock_log_addr, 0, sizeof(mock_lock_log_addr));
    memset(mock_lock_log_is_lock, 0, sizeof(mock_lock_log_is_lock));
    mock_irq_save_calls = mock_irq_restore_calls = mock_irq_enable_calls = 0;
    mock_irq_state = 0;
    mock_log_err_calls = mock_log_warn_calls = mock_log_info_calls = 0;
    mock_switch_calls = 0;
    mock_switch_prev = mock_switch_next = NULL;
    mock_switch_hook = NULL;
#ifndef BLOCKER_RUNTIME_REAL_FAIR
    mock_update_curr_calls = 0;
    mock_enqueue_calls = 0;
    mock_enqueue_last = NULL;
    mock_enqueue_rq = NULL;
    mock_dequeue_calls = 0;
    mock_pick_next = NULL;
    mock_idle_task = NULL;
#endif
    mock_ipi_send_calls = 0;
    mock_ipi_dest_apic_id = 0;
    mock_ipi_vector = 0;
    mock_ipi_need_resched_at_send = 0;
#ifdef BLOCKER_TEST_SPIES
    mock_arch_notify_calls = 0;
    mock_arch_notified_cpu = 0;
    mock_arch_notify_need_at_hook = 0;
    mock_scan_blockers_calls = 0;
    mock_arch_scan_blockers = -1;
#endif

    /* Fresh idle fixture: init_task_union.task is the idle task on CPU0
     * (core.c's INIT_TASK initialiser already ran via its own definition;
     * the fields below re-publish the scheduling-visible surface). */
    init_task_union.task.state = TASK_RUNNING;
    init_task_union.task.pid = 0;
    init_task_union.task.cpu = 0;
    sched_bsp_early_cpumask_word = 1ULL;
    init_task_union.task.allowed_cpus.bits = &sched_bsp_early_cpumask_word;
    init_task_union.task.on_rq = false;
    init_task_union.task.on_cpu = 1;
    init_task_union.task.in_schedule = 0;
    init_task_union.task.blocker.type = BLOCKER_NONE;
    init_task_union.task.blocker.check = NULL;
    init_task_union.task.thread = &init_thread;
    list_init(&init_task_union.task.list);
    percpu_data[0].idle = &init_task_union.task;
    percpu_data[0].online = 1;
    percpu_data[0].scheduler_ok = 1;
    user_init_task = NULL;
    user_init_pid = 0;
    mock_sched_current = &init_task_union.task;
#ifndef BLOCKER_RUNTIME_REAL_FAIR
    mock_idle_task = &init_task_union.task;
#endif
}
#endif /* BLOCKER_TEST_SPIES */

#else /* ══ Production object: the surface above is declarations ══ */

/* core.c defines mm_t itself is NOT true — the real mm_t lives in the
 * skipped sched/task.h.  The mock's mm_t (shared section) is the one
 * both the fixture and core.c's `mm_t init_mm = {...}` definition use;
 * nothing further is needed in this branch. */

#endif /* TEST_PLATFORM_H */

#endif /* BLOCKER_RUNTIME_H */
