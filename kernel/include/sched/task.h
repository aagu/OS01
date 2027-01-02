#ifndef KERNEL_TASK_H
#define KERNEL_TASK_H

#include <list.h>
#include <stdint.h>
#include <config/limits.h>
#include <sys/types.h>      // pid_t (task_struct.pgrp/session, signal_pgrp)
#include <arch/cpu.h>
#include <arch/context.h>   // facade: per-arch thread_t + current/switch ops
                            // (also defines STACK_SIZE)
#include <arch/thread.h>
#include <fs/file.h>
#include <uapi/time.h>
#include <rbtree.h>
#include <stdbool.h>
#include <lib/cpumask.h>
#include <arch/spinlock.h>
#include <time/timer.h>

#ifndef SIG_BIT
#define SIG_BIT(sig) (1ULL << ((unsigned)((sig) - 1)))
#endif

/* ── Blocker framework ─────────────────────────── */
#define BLOCKER_NONE      0
#define BLOCKER_WAITPID   1
#define BLOCKER_NANOSLEEP 2

struct task_struct;
struct thread_group;
typedef bool (*blocker_check_t)(struct task_struct *waiter);

typedef struct blocker {
    int type;                  // BLOCKER_NONE when not blocked
    blocker_check_t check;     // callback: returns true when condition met
    bool signal_can_wake;      // can a pending signal break this block?
} blocker_t;

typedef struct blocker_data {
    // Deprecated: do_waitpid no longer reads/writes this (it re-scans the
    // task list to reap).  Kept to avoid changing task_t layout — do not
    // rely on it.  Remove it only alongside a full task_t layout review.
    struct task_struct *waited_child;
    int64_t waited_pid;
} blocker_data_t;

/* ── Blocker API ──────────────────────────────── */
int  blocker_wait(blocker_check_t check, int type, bool signal_can_wake);
void blocker_wake(struct task_struct *task);

#define CLONE_FS (1 << 0)
#define CLONE_FILES (1 << 1)
#define CLONE_SIGNAL (1 << 2)

// STACK_SIZE (32 KiB) now lives in <arch/context.h> — same value on both
// architectures (spec §6); task.h keeps it available transitively.

extern char _text;
extern char _etext;
extern char _data;
extern char _edata;
extern char _rodata;
extern char _erodata;
extern char _bss;
extern char _ebss;
extern char _end;

extern uint64_t _stack_start;

extern void idle_resume(void);

#define TASK_RUNNING (1 << 0)
#define TASK_INTERRUPTIBLE (1 << 1)
#define TASK_UNINTERRUPTIBLE (1 << 2)
#define TASK_ZOMBIE (1 << 3)
#define TASK_STOPPED (1 << 4)

#define PF_KTHREAD (1 << 0)
#define PF_PROCESS (1 << 1)
#define PF_THREAD (1 << 2)
#define PF_LINUX_ABI (1 << 3)
#define PF_SELF_REAP   (1 << 5)   // kthread exited; __switch_to epilogue frees it
#define PF_KERNEL_WAIT (1 << 6)   // idle-parented test child may be reaped via kernel WNOHANG wait

// task_struct.comm length (monitor spec §5.1): 63 name bytes + NUL.
#define TASK_COMM_LEN 64
#define TASK_CMDLINE_LEN 256

// waitpid options (keep WUNTRACED == 4 to match libc/include/sys/wait.h ABI)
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

typedef struct mm_struct
{
    // Physical address of the top-level page table (PGD on x86_64,
    // TTBR0_EL1 on aarch64). The kernel never dereferences this
    // directly; vmm.c Phy_To_Virt()s it on demand.
    uint64_t *pgdir;

    uint64_t start_code, end_code; // start and end address of code segment
    uint64_t start_data, end_data; // start and end address of data segment
    uint64_t start_rodata, end_rodata; // start and end address of read-only data segment
    uint64_t start_brk, end_brk; // start and end address of break segment, used in dynamic memory allocation
    uint64_t start_stack; // base address pointer of stack segment
    uint64_t relro_start, relro_end; // page-aligned main-ELF PT_GNU_RELRO window (0 if none)

    // ── mmap / VMA support ──────────────────────────────
    list_t   vma_list;    // sorted by vm_start
    uint64_t mmap_base;   // start search address for mmap
    spinlock_T lock;      // guards munmap/MAP_FIXED/mprotect vs getrandom write

    // ── Reference counting & teardown (lifecycle-2 §2.2) ──
    uint32_t refcount;
    void (*release)(struct mm_struct *);
    void *release_ctx;

    // ── AArch64 maps/VM-edit synchronization (lifecycle-2 §4) ──
    bool maps_edit_active;
    // Architecture-managed ASID (AArch64 TTBR0_EL1 ASID, 0 if unassigned).
    // Lives inside the 7-byte alignment hole before resident_bytes (zero growth).
    uint16_t arch_asid;

    // ── Resident RAM accounting (RSS 1) ───────────────────────
    // Total resident user RAM in bytes (4 KiB / 2 MiB normal pages,
    // including COW, shared backing, and stashed PROT_NONE leaves;
    // excluding device-window VMA_IO / VM_DEVICE mappings).
    // Maintained atomically so /proc/<pid>/status can read under
    // task_list_lock without taking mm->lock.
    uint64_t resident_bytes;
} mm_t;

_Static_assert(__builtin_offsetof(mm_t, arch_asid) + sizeof(uint16_t) <=
               __builtin_offsetof(mm_t, resident_bytes),
               "mm_t.arch_asid must fit in alignment hole before resident_bytes");
_Static_assert(__builtin_offsetof(mm_t, resident_bytes) ==
               __builtin_offsetof(mm_t, maps_edit_active) + 8,
               "mm_t.arch_asid must not grow mm_t");

#include <memory/mm_rss.h>

// thread_t is architecture-specific and lives in the per-arch context
// header selected by <arch/context.h> (x86_64 keeps the exact pre-facade
// field order; aarch64 has its own saved set).  It is complete by the
// time task_struct below is defined because the facade is included first.
typedef struct thread_struct thread_t;

typedef struct task_struct
{
    list_t list; // link each task in task_list
    volatile int64_t state; // task state, RUNNING, SLEEPING, INTERRUPTIBLE
    uint64_t flags; // task flags, e.g. PF_KTHREAD, PF_PROCESS, PF_THREAD

    mm_t *mm; // memory management struct, e.g. page table
    thread_t *thread; // thread struct, save thread context before switching

    // address limit, e.g. userpace 0x0000000000000000 ~ 0x000000007fffffffffffff, 
    // kernel 0x0000000080000000 ~ 0x00000000ffffffffffffffff
    uint64_t addr_limit;

    int64_t pid; // process id
    pid_t pgrp;       // 进程组 ID（fork 继承父；setpgid 可改）
    pid_t session;    // 会话 ID（fork 继承父；setsid 可改）
    int64_t counter; // time slice counter, used in round-robin scheduling
    int64_t signal; // pending mask: bit N-1 = signal N is pending (SIGINT == bit 1)
    int64_t blocked; // blocked mask: bit N-1 = signal N is blocked (SIGINT == bit 1)
    int64_t priority; // priority, used in priority scheduling
    // ── EEVDF scheduling fields ────────────────────────
    rbtree_node_t rb_node;    // node on per-CPU runqueue rbtree
    uint64_t      vruntime;   // accumulated virtual runtime (ticks)
    uint64_t      deadline;   // vruntime + slice, rbtree sort key
    bool          on_rq;      // true when on a CPU's runqueue
    bool          irq_return_migratable; // true only across EL0 IRQ-return schedule()

    // ── Real runtime in ticks (monitor plan Task 2, spec §2.1) ──
    // Independent of vruntime (wakeups/fork/migration perturb vruntime,
    // so it is not a wall-runtime delta source).  Atomically fetch-added
    // once per timer tick by sched_account_tick() for the interrupted
    // non-idle task; explicitly zeroed on every creation path and after
    // fork so a child never inherits the parent's runtime.
    uint64_t      runtime_ticks;

    // ── Task identity (monitor plan Task 4, spec §5.1) ─────────
    // birth_id: global atomic creation sequence number (stable key for
    //   the monitor's (pid, birth_id) history table);
    // start_ns: monotonic creation time (arch_clocksource_read_ns);
    // comm:     NUL-terminated display basename, at most 63 bytes.
    // All three are initialized by task_identity_init() BEFORE the task
    // is published to the task table.  comm reads/writes (fork inherit,
    // exec rename, procfs snapshot copy) share task_list_lock;
    // birth_id/start_ns are written pre-publication and never change.
    uint64_t      birth_id;
    uint64_t      start_ns;
    char          comm[TASK_COMM_LEN];
    uint32_t cpu; // CPU affinity — which CPU owns this task (for SMP)

    // ── CPU mask (thermal plan Task 2) ─────────────────────────
    // Bit N == 1: this task is eligible to run on percpu_data[N].
    // Dynamically allocated to num_cpus bits; idle tasks seed only
    // their own bit (BSP idle → 1, AP idle → (1 << ap_cpu_id)).
    // Normal tasks default to all bits — covers every online CPU
    // plus any future AP that joined after fork.  Pinned kernel services
    // (e.g. the thermal worker) carry a single-bit mask chosen by
    // kernel_thread_on_cpu().  The mask is set BEFORE the task is
    // published to the task list / runqueue; enqueue_task refuses
    // to place the task on a CPU whose bit is zero (and the
    // balancer refuses to migrate it across the bit boundary).
    cpumask_t allowed_cpus;

    blocker_t blocker;              // current block state (BLOCKER_NONE = not blocked)
    blocker_data_t blocker_data;    // per-type blocking data

    // ── Sleep deadline (nanoseconds) ────────────────────
    // When a task blocks in nanosleep (BLOCKER_NANOSLEEP), its
    // nanosleep_should_unblock callback checks clocksource_read_ns() >= wakeup_ns.
    // Generic: reusable by any future time-based block (timer_wait, etc.).
    uint64_t wakeup_ns;

    void *fpu_save; // 512-byte FXSAVE/FXRSTOR area (16-byte aligned)

    void *stack_alloc_base; // original malloc ptr (before STACK_SIZE alignment)

    // ── File descriptor table ──────────────────────────
    struct files_struct *files;     // per-process fd table

    // ── Resource limits (ARCH-10 Task 5) ───────────────
    uint64_t nofile_soft;
    uint64_t nofile_hard;
    spinlock_T nofile_lock;

    // ── Process tree ───────────────────────────────────
    struct task_struct *parent;     // parent process (for waitpid)
    int64_t exit_code;              // exit status (harvested by waitpid)
    list_t wait_list;               // tasks waiting on this process

    // ── I/O wait queue node ────────────────────────────
    // When a task blocks on I/O (tty, pipe, etc.), its
    // io_wait_node is added to the device's wait queue.
    // Use list_is_empty(&t->io_wait_node) to check if
    // the task is NOT currently waiting on any I/O.
    list_t io_wait_node;

    // ── Nested-schedule guard (Linux preempt_count idea) ──
    // PER-TASK: set by schedule() while this task is inside it,
    // cleared on the switch_to resume path (or the very first
    // switch-in entry).  Blocks a tick's do_resched from re-entering
    // schedule() on top of an in-flight one.
    uint32_t in_schedule;

    // ── on_cpu (Linux on_cpu semantics) ──────────────────
    // 1 = this task is currently ON a CPU (running or being
    // switched): its kernel stack is in use.  0 = off-CPU; only
    // then may a waiter free it (do_waitpid reap, or __switch_to's
    // PF_SELF_REAP epilogue for kthreads).  do_exit sets 1 at entry
    // and only becomes reapable after __switch_to clears it.
    uint32_t on_cpu;

    // ── Signal handling ────────────────────────────────
    struct sigaction sighand[NSIG]; // registered signal handlers

    // ── Controlling terminal ─────────────────────────────
    // Job-control background enforcement (SIGTTIN/SIGTTOU) is reachable
    // only through CTTY_PTY today: only the PTY paths (TIOCSCTTY and
    // ptsN open) ever assign ctty.  CTTY_PHYS is reserved — no kernel
    // path assigns it yet, so the physical-console check sites in
    // tty.c are currently pass-through.
    enum ctty_type { CTTY_NONE = 0, CTTY_PHYS, CTTY_PTY } ctty_type;
    void *ctty;  // → tty_t (CTTY_PHYS) or pty_t (CTTY_PTY)

    // ── Fault recovery (uaccess) ─────────────────────────────
    // Set by copy_to_user_ft / copy_from_user_ft / strnlen_user (Task 2).
    // do_page_fault (kernel-mode branch) longjmps here when cr2 < addr_limit.
    // NULL = no recovery slot armed; a fault then takes the normal panic path.
    // Initialized to NULL via the memset(tsk, 0, sizeof(task_t)) call sites
    // (see task.c do_fork / kernel_thread), so no extra INIT_TASK field is
    // needed for the idle task.
    void **fault_jmp;              // points into the caller's os01_jmp_buf
    void (*fault_cleanup)(void *); // optional resource release (Task 2 wiring)
    void *fault_cleanup_arg;       // opaque arg to fault_cleanup

    /* POSIX interval timers & CPU tick accounting (spec 2026-11-28-itimer-design) */
    struct timer it_real;                /* ITIMER_REAL wheel node (embedded) */
    uint64_t it_real_deadline_ns;        /* absolute clocksource deadline */
    uint64_t it_real_interval_ns;        /* 0 = one-shot */
    uint64_t it_virt_expire_ticks;       /* ITIMER_VIRTUAL remaining ticks */
    uint64_t it_virt_interval_ticks;
    uint64_t it_prof_expire_ticks;       /* ITIMER_PROF remaining ticks */
    uint64_t it_prof_interval_ticks;
    uint64_t utime_ticks;                /* user-mode tick counter */
    uint64_t stime_ticks;                /* kernel-mode tick counter */
    uint64_t abort_wait_signals;         /* deliverable signal snapshot for blocker_wait */

    /* ── #PF 入口 CR2 快照（2026-12-10 churn 缺陷的常驻 canary）────────
     * `ENTRY(page_fault)` 尽早读到的 CR2 存在这里。task_t 与任务内核栈
     * 同处一个 task_union 分配（见下方 union），所以即使入口窗口内发生
     * schedule() 切到另一任务再切回，本快照也不会被覆盖；per-CPU 槽位
     * 会被另一任务的缺页改写，故不能用。do_page_fault 将其与自己读到的
     * CR2 比对，不等即输出 CR2RACE——向量 14 的 interrupt gate 已使
     * 「投递 → 桩读 CR2」窗口原子化，该日志再现即代表窗口被重新打开。 */
    uint64_t pf_entry_cr2;   /* 由 entry.S 的 #PF 桩写入 */
    uint64_t pf_cr2_raced;   /* 1 = do_page_fault 发现两次 CR2 读值不同 */

    /* ── Single-process multithreading (thread_group_t) ─────── */
    int64_t tgid;                    /* process ID (equals group leader->pid) */
    struct thread_group *tg;         /* NULL for single-threaded tasks until first thread */
    list_t tg_node;                  /* node on tg->members */
    int *clear_child_tid;            /* user address zeroed + futex-woken on thread exit */
    uint64_t kq_sig_interest;        /* bit N = task sleeps in kevent() watching signal N */
    uint64_t pledge_deny_mask;       /* monotonic syscall deny mask (OS01_PLEDGE_*) */
    char     cmdline[TASK_CMDLINE_LEN];
    uint16_t cmdline_len;

    /* ── POSIX job control (appended at tail to preserve prefix offsets) ── */
    int      stop_sig;           /* signal that last stopped this task */
    uint32_t cont_seq;           /* monotonic SIGCONT epoch (single-thread) */
    bool     wait_stop_pending;  /* WUNTRACED one-shot pending report */
    bool     wait_cont_pending;  /* WCONTINUED one-shot pending report */
    int      waited_options;     /* blocker_wait(BLOCKER_WAITPID) options */

    /* ── Real-time signal queue & SA_RESTART state (rt_sigaction) ──────── */
    spinlock_T sigq_lock;        /* leaf lock protecting sigq[] + signal bits */
    uint32_t   sigq_seq;         /* monotonic FIFO enqueue sequence */
    struct sigqueue_entry {
        uint8_t  used;
        uint8_t  sig;            /* 1..64 */
        int16_t  si_code;
        int32_t  sender_pid;
        uint32_t sender_uid;
        uint32_t seq;
        uint64_t sigval_raw;     /* union sigval raw 64-bit payload */
    } sigq[32];                  /* OS01_SIGQUEUE_MAX inline entries */
    bool     syscall_restart_pending;
    uint64_t syscall_restart_nr;     /* x86_64: original regs->rax */
    uint64_t syscall_restart_arg0;   /* aarch64: original regs->x0 */
} task_t;

#define OS01_SIGQUEUE_MAX 32
typedef struct sigqueue_entry sigqueue_entry_t;

union task_union
{
    task_t task;
    char stack[STACK_SIZE];
} __attribute__((aligned(8))); // 8 Byte aligned
extern mm_t init_mm;
extern thread_t init_thread;
extern union task_union init_task_union;
extern uint64_t sched_bsp_early_cpumask_word;
/* P3 (remove-nr-cpus §3.3.1): the per-CPU idle pointers live in
 * percpu_data[cpu].idle; the vestigial init_task[] array is gone. */

#define INIT_TASK(task)               \
{                                     \
    .state = TASK_UNINTERRUPTIBLE,    \
    .flags = PF_KTHREAD,              \
    .list = {&(task).list, &(task).list}, \
    .mm = &init_mm,                   \
    .thread = &init_thread,           \
    .addr_limit = 0xffff800000000000, \
                .blocked = 0, \
    .pid = 0,                         \
    .pgrp = 1,                        \
    .session = 1,                     \
    .counter = 0,                     \
    .signal = 0,                      \
    .priority = 2,                    /* idle task quantum = 20 ms */ \
    .ctty_type = CTTY_NONE,           \
    .ctty = NULL,                     \
    .comm = "idle",                   /* monitor spec §5.1: kernel threads are named */ \
    .allowed_cpus = { .bits = &sched_bsp_early_cpumask_word }, /* BSP idle stays on cpu 0 forever */ \
    .nofile_soft = OS01_NOFILE_CAPACITY, \
    .nofile_hard = OS01_NOFILE_CAPACITY, \
    .nofile_lock = SPINLOCK_INIT, \
    .sigq_lock = SPINLOCK_INIT, \
    .it_real = { .list = { &(task).it_real.list, &(task).it_real.list }, \
                 .type = TIMER_TYPE_ITIMER_REAL }, \
}

/* Initialize embedded interval-timer state on an unpublished task. */
static inline void itimer_task_init(struct task_struct *t)
{
    list_init(&t->it_real.list);
    t->it_real.expire_jiffies = 0;
    t->it_real.func = NULL;
    t->it_real.data = t;
    t->it_real.active = 0;
    t->it_real.running = 0;
    t->it_real.type = TIMER_TYPE_ITIMER_REAL;
    t->it_real_deadline_ns = 0;
    t->it_real_interval_ns = 0;
    t->it_virt_expire_ticks = 0;
    t->it_virt_interval_ticks = 0;
    t->it_prof_expire_ticks = 0;
    t->it_prof_interval_ticks = 0;
    t->utime_ticks = 0;
    t->stime_ticks = 0;
    t->abort_wait_signals = 0;
}


/* ── Compatibility aliases (facade-backed) ─────────────────────
 * The implementations moved to <arch/context.h>: arch_current_task()
 * (per-arch static inline) and arch_task_switch() (x86: inline-asm
 * macro; aarch64: extern until Phase 3).  These aliases keep every
 * pre-facade caller — including arch/x86_64/intr/trap.c's deliberate
 * non-`current` use on IST stacks — source-compatible. */
#define switch_to(prev, next) arch_task_switch(prev, next)
#define get_current_task() arch_current_task()
#define current arch_current_task()


int64_t spawn_user_task(const char *path, const char *const *argv);
void schedule(void);
_Noreturn void do_exit(uint64_t status);
struct rusage;
int64_t do_waitpid(int64_t pid, int *user_status, int options);
int64_t do_wait4(int64_t pid, int *user_status, int options,
                 struct rusage *user_rusage);

// ── Kernel thread API ──────────────────────────────────────
// Create a PF_KTHREAD task that runs fn(arg), then do_exit(0).
// Returns the new task_t or NULL on failure.
struct task_struct *create_kthread(uint64_t (*fn)(uint64_t), uint64_t arg,
                                   const char *name);
/* Cooperatively hand the CPU to another runnable task. The caller's IRQ
 * state is restored when this task resumes. */
void kthread_yield(void);

// Create a PF_KTHREAD task that runs fn(arg), then do_exit(0).
// Returns the new pid (>= 0), or a negative errno on failure.
// Unlike create_kthread(), this does NOT do a second lockless
// task-list scan to recover a task_t* — the returned pid is the
// authoritative "did it get created" signal, safe under SMP.
int kernel_thread(uint64_t (*fn)(uint64_t), uint64_t arg, uint64_t flags);

// Pin a new kernel service task to a single CPU (thermal plan Task 2).
// cpu must satisfy:
//   * cpu < num_cpus
//   * percpu_data[cpu].online
//   * percpu_data[cpu].scheduler_ok (the target CPU has finished its
//     per-CPU init and is actually scheduling).
// On failure returns -EINVAL (bad cpu, not online, not scheduler_ok)
// or -ENOMEM (kernel_thread allocation failed).  Otherwise returns
// the new pid (>= 0).  Pinning is a single-bit allowed_cpus = (1<<cpu);
// the task is created via kernel_thread() so its lifecycle matches
// every other kthread.
int kernel_thread_on_cpu(uint64_t (*fn)(uint64_t), uint64_t arg, unsigned cpu);

/* User stack layout (separate 2MB page at 0x800000).
 * The 2MB page at 0x600000 is left unmapped as a stack guard —
 * overflow past the stack bottom triggers #PF instead of silent
 * corruption of code/data below. */
/* ── EEVDF scheduler ─────────────────────────── */
void task_wake(struct task_struct *t);
bool task_finish_switch(struct task_struct *prev);

/* Snapshot a task's CPU and state under the runqueue lock of the CPU it
 * sits on, with the migration recheck (the task may move between the
 * lockless t->cpu read and the lock acquisition).  @cpu_out / @state_out
 * may be NULL.  Takes rq_lock — the innermost lock in the scheduler
 * order. */
void task_cpu_state_snapshot(struct task_struct *task,
                             uint32_t *cpu_out, int64_t *state_out);

// ── Safe task-list insertion (SMP-aware) ───────────
// Must be used by any code outside task.c that adds
// tasks to the global list (e.g. smp_boot_aps).
// Holds task_list_lock so concurrent schedule()
// scanners on other CPUs see a consistent list.
void task_list_add(struct task_struct *tsk);

// ── Exported for use by syscall implementations ──────────
extern spinlock_T task_list_lock;
list_t *task_list_next(list_t *pos);

/* Locate a task by PID on the global task list.
 * Caller MUST hold task_list_lock (with IRQs disabled). */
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

// ── SMP-safe signal delivery ──────────────────────
// Finds task by pid and delivers signal under
// task_list_lock.  Returns 0 on success, -ESRCH if
// the task doesn't exist, -EPERM if the target is
// a kernel thread or init.
int task_send_signal(int pid, int sig);

// ── signal_pgrp ─────────────────────────────────────────
// Sends a signal to all tasks in process group `target`.
// Skips PF_KTHREAD tasks per spec §3.3.
// Returns 0 on match, -ESRCH if no match, 0 if target==0 (silent no-op).
int signal_pgrp(pid_t target, int sig);

// ── SMP-safe fd-table pinning ─────────────────────────
// Finds task by pid under task_list_lock, pins its files_t, returns
// it (or NULL).  Caller owns a reference and must files_unpin() it.
// Caller does NOT touch task_t after return.
files_t *task_files_pin_by_pid(int pid);

// ── SMP-safe user mm pinning ─────────────────────────────
// Finds task by pid under task_list_lock, pins its user mm (not NULL,
// not &init_mm), returns it (or NULL).  Caller owns a reference and
// must mm_put() it outside task_list_lock.
mm_t *task_mm_get_by_pid(int pid);

// ── Task identity (monitor plan Task 4, spec §5.1) ─────────
// Implemented in kernel/sched/identity.c; host harness CASE=procfs
// drives these directly.  See identity.c for the full protocol.
uint64_t task_next_birth_id(void);
const char *task_basename(const char *path);
// Pre-publication init: birth_id + start_ns + zero runtime + comm.
void task_identity_init(task_t *tsk, const char *name);
// comm writes below share task_list_lock with the procfs snapshot copy.
// Caller holds task_list_lock (or owns the task pre-publication).
void task_comm_set(task_t *tsk, const char *name);
// fork: copy the parent's comm ONLY (never runtime/birth_id/start_ns).
// Caller holds task_list_lock.
void task_comm_inherit(task_t *child, const task_t *parent);
// exec commit: pre-copy basename(path) to out[TASK_COMM_LEN]; returns
// false on NULL or empty basename.
bool task_comm_prepare_exec(const char *path, char out[TASK_COMM_LEN]);
// exec commit: rename to basename(path) under task_list_lock.  Takes
// the lock itself; returns 0 or -EINVAL (comm untouched on failure).
int task_comm_apply_exec(task_t *tsk, const char *path);
// exec commit: store NUL-separated argv (or path fallback) under task_list_lock.
void task_cmdline_apply_exec(task_t *tsk, const char *path,
                             const char *const *argv);

#ifdef OS01_SELFTEST
/* selftest-only auxv probe (spec 2026-09-17 §7 Layer 2).
 * Builds a fresh initial stack into a private static 2MB buffer and
 * walks the emitted auxv, converting each a_val (user VA) into a kernel
 * pointer inside that buffer so selftest can dereference it directly. */
int task_selftest_auxv_probe(char *const argv[], char *const envp[],
                             uint64_t *out_rsp, uint64_t *out_auxv_kptr,
                             uint64_t *out_at_random_kptr,
                             uint64_t *out_at_platform_kptr);
#endif

#endif
